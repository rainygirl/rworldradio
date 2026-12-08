#include "HttpAudioIO.h"

#include "HttpClient.h"

#include <Autolock.h>
#include <DataIO.h>
#include <HttpResult.h>
#include <Url.h>
#include <UrlProtocolRoster.h>
#include <UrlRequest.h>

#include <sys/socket.h>
#include <sys/time.h>
#include <syslog.h>

#ifdef HAIKU_HAS_OPENSSL
#include <NetworkAddress.h>
#include <Socket.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <openssl/err.h>
#include <openssl/ssl.h>
#endif

// See the matching comment in NetworkFetch.cpp: these classes live in
// BPrivate::Network on Haiku builds where the classic Url Kit was moved to
// a private header.
using namespace BPrivate::Network;

namespace {
// Same rationale as HlsAdapterIO's timeout - how long Open() waits for the
// first bytes before giving up.
const bigtime_t kHttpAudioTimeout = 20000000;

// Pipe mode ring: about a minute of a 128 kbit/s station.
const size_t kPipeRingSize = 1024 * 1024;

// A connection that delivers nothing for this long is dead (a silently
// stalled TCP stream otherwise blocks the worker forever).
const int kStreamReadTimeoutSeconds = 15;

void
WaitOn(pthread_cond_t* cond, pthread_mutex_t* lock, bigtime_t timeout)
{
	struct timeval now;
	gettimeofday(&now, NULL);
	bigtime_t until = (bigtime_t)now.tv_sec * 1000000 + now.tv_usec + timeout;
	struct timespec when;
	when.tv_sec = until / 1000000;
	when.tv_nsec = (until % 1000000) * 1000;
	pthread_cond_timedwait(cond, lock, &when);
}
}

class HttpAudioIO::Sink : public BDataIO {
public:
	explicit Sink(HttpAudioIO* owner) : fOwner(owner) {}

	ssize_t Write(const void* buffer, size_t size)
	{
		return fOwner->WriteChunk(buffer, size);
	}

	ssize_t Read(void*, size_t) { return B_NOT_ALLOWED; }

private:
	HttpAudioIO* fOwner;
};

HttpAudioIO::HttpAudioIO(const std::string& url, bool pipe)
	:
	BAdapterIO(B_MEDIA_STREAMING | B_MEDIA_SEEKABLE, kHttpAudioTimeout),
	fUrl(url),
	fInputAdapter(NULL),
	fWorkerThread(-1),
	fInitSem(create_sem(0, "http-audio-init")),
	fInitReleased(false),
	fInitSucceeded(false),
	fRequestLock("http-audio-request"),
	fRequest(NULL),
	fSocket(NULL),
	fSsl(NULL),
	fStopRequested(0),
	fPipe(pipe),
	fRing(NULL),
	fRingSize(0),
	fRingRead(0),
	fRingFill(0),
	fWorkerDone(false)
{
	pthread_mutex_init(&fPipeLock, NULL);
	pthread_cond_init(&fPipeCond, NULL);
	if (fPipe) {
		fRing = new uint8[kPipeRingSize];
		fRingSize = kPipeRingSize;
	}
}

HttpAudioIO::~HttpAudioIO()
{
	RequestStop();
	if (fWorkerThread >= 0) {
		status_t exitValue;
		wait_for_thread(fWorkerThread, &exitValue);
	}
	delete_sem(fInitSem);
	pthread_cond_destroy(&fPipeCond);
	pthread_mutex_destroy(&fPipeLock);
	delete[] fRing;
}

void
HttpAudioIO::RequestStop()
{
	atomic_set(&fStopRequested, 1);
	{
		BAutolock lock(fRequestLock);
		if (fRequest != NULL)
			fRequest->Stop();
#ifdef HAIKU_HAS_OPENSSL
		// Shutting the socket down out from under the worker thread is
		// what unblocks a pending SSL_read() - OpenSSL has no separate
		// cancellation call. shutdown() rather than close(): it wakes a
		// blocked recv() for sure, and the worker still owns (and later
		// deletes) the socket.
		if (fSocket != NULL)
			shutdown(fSocket->Socket(), SHUT_RDWR);
#endif
	}
	pthread_mutex_lock(&fPipeLock);
	pthread_cond_broadcast(&fPipeCond);
	pthread_mutex_unlock(&fPipeLock);
}

ssize_t
HttpAudioIO::Read(void* buffer, size_t size)
{
	if (!fPipe)
		return BAdapterIO::Read(buffer, size);
	if (size == 0)
		return 0;

	pthread_mutex_lock(&fPipeLock);
	bigtime_t waitStart = system_time();
	bool reported = false;
	while (fRingFill == 0 && !fWorkerDone
		&& atomic_get(&fStopRequested) == 0) {
		WaitOn(&fPipeCond, &fPipeLock, 100000);
		if (!reported && system_time() - waitStart > 2000000) {
			syslog(LOG_INFO, "rworldradio: no stream data for 2 s");
			reported = true;
		}
	}
	if (atomic_get(&fStopRequested) != 0) {
		pthread_mutex_unlock(&fPipeLock);
		return B_INTERRUPTED;
	}
	size_t count = size < fRingFill ? size : fRingFill;
	for (size_t done = 0; done < count;) {
		size_t run = fRingSize - fRingRead;
		if (run > count - done)
			run = count - done;
		memcpy((uint8*)buffer + done, fRing + fRingRead, run);
		fRingRead = (fRingRead + run) % fRingSize;
		done += run;
	}
	fRingFill -= count;
	pthread_cond_broadcast(&fPipeCond);
	pthread_mutex_unlock(&fPipeLock);
	return count;
}

ssize_t
HttpAudioIO::ReadAt(off_t position, void* buffer, size_t size)
{
	// pipe mode is a sequential stream: the position is not used
	if (fPipe)
		return Read(buffer, size);
	return BAdapterIO::ReadAt(position, buffer, size);
}

void
HttpAudioIO::GetFlags(int32* flags) const
{
	*flags = B_MEDIA_STREAMING | B_MEDIA_SEEK_BACKWARD;
}

status_t
HttpAudioIO::Open()
{
	fInputAdapter = BuildInputAdapter();

	fWorkerThread = spawn_thread(&HttpAudioIO::WorkerThreadEntry,
		"http-audio-worker", B_NORMAL_PRIORITY, this);
	if (fWorkerThread < 0)
		return fWorkerThread;
	resume_thread(fWorkerThread);

	status_t err = acquire_sem_etc(fInitSem, 1, B_RELATIVE_TIMEOUT, kHttpAudioTimeout);
	if (err != B_OK)
		return err;
	if (!fInitSucceeded)
		return B_ERROR;

	return BAdapterIO::Open();
}

status_t
HttpAudioIO::WorkerThreadEntry(void* cookie)
{
	HttpAudioIO* io = static_cast<HttpAudioIO*>(cookie);
	io->RunWorker();
	pthread_mutex_lock(&io->fPipeLock);
	io->fWorkerDone = true;
	pthread_cond_broadcast(&io->fPipeCond);
	pthread_mutex_unlock(&io->fPipeLock);
	if (io->fPipe && atomic_get(&io->fStopRequested) == 0)
		syslog(LOG_INFO, "rworldradio: the station closed the stream");
	return B_OK;
}

void
HttpAudioIO::ReleaseInitOnce(bool success, const std::string& error)
{
	if (fInitReleased)
		return;
	fInitReleased = true;
	fInitSucceeded = success;
	if (!success)
		fInitError = error;
	release_sem(fInitSem);
}

ssize_t
HttpAudioIO::WriteChunk(const void* buffer, size_t size)
{
	if (atomic_get(&fStopRequested) != 0)
		return B_INTERRUPTED;
	if (fPipe) {
		const uint8* bytes = static_cast<const uint8*>(buffer);
		size_t done = 0;
		pthread_mutex_lock(&fPipeLock);
		while (done < size && atomic_get(&fStopRequested) == 0) {
			if (fRingFill == fRingSize) {
				// the reader is behind: wait for room (TCP holds the rest)
				WaitOn(&fPipeCond, &fPipeLock, 100000);
				continue;
			}
			size_t write = (fRingRead + fRingFill) % fRingSize;
			size_t run = fRingSize - write;
			if (run > fRingSize - fRingFill)
				run = fRingSize - fRingFill;
			if (run > size - done)
				run = size - done;
			memcpy(fRing + write, bytes + done, run);
			fRingFill += run;
			done += run;
			pthread_cond_broadcast(&fPipeCond);
		}
		pthread_mutex_unlock(&fPipeLock);
		if (done > 0)
			ReleaseInitOnce(true);
		return done > 0 ? (ssize_t)done : B_INTERRUPTED;
	}
	ssize_t written = fInputAdapter->Write(buffer, size);
	if (written > 0)
		ReleaseInitOnce(true);
	return written;
}

void
HttpAudioIO::RunWorker()
{
#ifdef HAIKU_HAS_OPENSSL
	RunWorkerOpenSsl();
#else
	RunWorkerUrlRequest();
#endif
}

#ifdef HAIKU_HAS_OPENSSL

// URL parsing, redirect resolution and header lookup are shared with
// NetworkFetch via HttpClient - both need the same http(s):// slicing and
// the same Location-following, and NetworkFetch's finite-body GetBody()
// reuses these same three helpers under the hood. See HttpClient.h.

void
HttpAudioIO::RunWorkerOpenSsl()
{
	// Follows up to a few redirects and speaks both http and https: on builds
	// with an embedded decoder RadioPlayer routes EVERY non-HLS stream here
	// (not only https), and station URLs commonly 30x to the real endpoint,
	// sometimes on the other scheme. Success is signalled by the first
	// WriteChunk(); Open() blocks on that until it fires or times out.
	std::string url = fUrl;
	const int kMaxRedirects = 5;

	for (int redirect = 0; redirect <= kMaxRedirects; redirect++) {
		HttpClient::ParsedUrl parsed = HttpClient::ParseUrl(url);
		if (!parsed.valid) {
			ReleaseInitOnce(false, "invalid or unsupported stream URL");
			return;
		}

		BNetworkAddress address;
		status_t err = address.SetTo(parsed.host.c_str(), parsed.port);
		if (err != B_OK) {
			ReleaseInitOnce(false, "could not resolve host: " + std::string(strerror(err)));
			return;
		}

		BSocket* socket = new BSocket();
		err = socket->Connect(address, kHttpAudioTimeout);
		if (err != B_OK) {
			delete socket;
			ReleaseInitOnce(false, "could not connect: " + std::string(strerror(err)));
			return;
		}
		struct timeval readTimeout = { kStreamReadTimeoutSeconds, 0 };
		setsockopt(socket->Socket(), SOL_SOCKET, SO_RCVTIMEO, &readTimeout,
			sizeof(readTimeout));

		// TLS only for https; a plain http target (initial or via redirect)
		// uses the raw socket with ssl left NULL.
		SSL_CTX* ctx = NULL;
		SSL* ssl = NULL;
		if (parsed.tls) {
			ctx = SSL_CTX_new(TLS_client_method());
			if (ctx == NULL) {
				delete socket;
				ReleaseInitOnce(false, "SSL context init failed");
				return;
			}
			SSL_CTX_set_default_verify_paths(ctx);
			ssl = SSL_new(ctx);
			SSL_set_fd(ssl, socket->Socket());
			SSL_set_tlsext_host_name(ssl, parsed.host.c_str());
		}

		// Publish socket/ssl so the destructor can close them out from under
		// a blocked read instead of waiting for the timeout.
		bool stopped = false;
		{
			BAutolock lock(fRequestLock);
			if (atomic_get(&fStopRequested) != 0)
				stopped = true;
			else {
				fSocket = socket;
				fSsl = ssl;
			}
		}
		if (stopped) {
			if (ssl != NULL)
				SSL_free(ssl);
			if (ctx != NULL)
				SSL_CTX_free(ctx);
			delete socket;
			ReleaseInitOnce(false, "stopped");
			return;
		}

		std::string errDetail;
		bool ok = true;

		if (parsed.tls) {
			int connectResult = SSL_connect(ssl);
			if (connectResult != 1) {
				char detail[64];
				snprintf(detail, sizeof(detail), "TLS handshake failed (SSL error %d)",
					SSL_get_error(ssl, connectResult));
				errDetail = detail;
				ok = false;
			}
		}

		if (ok) {
			std::string request = "GET " + parsed.path + " HTTP/1.1\r\n"
				"Host: " + parsed.host + "\r\n"
				"User-Agent: rworldradio\r\n"
				"Accept: */*\r\n"
				"Connection: close\r\n"
				"\r\n";
			int w = ssl != NULL
				? SSL_write(ssl, request.data(), (int)request.size())
				: (int)socket->Write(request.data(), request.size());
			if (w <= 0) {
				errDetail = "could not send request";
				ok = false;
			}
		}

		// Read the response header block; whatever audio arrives past the
		// blank line in the same read is kept as the first chunk.
		int statusCode = 0;
		std::string statusLine;
		std::string location;
		std::string leftover;
		bool gotHeaders = false;
		if (ok) {
			std::string headerBuf;
			char chunk[4096];
			for (;;) {
				int n = ssl != NULL
					? SSL_read(ssl, chunk, sizeof(chunk))
					: (int)socket->Read(chunk, sizeof(chunk));
				if (n <= 0) {
					errDetail = "connection closed before headers completed";
					ok = false;
					break;
				}
				headerBuf.append(chunk, n);
				size_t end = headerBuf.find("\r\n\r\n");
				if (end == std::string::npos) {
					if (headerBuf.size() > 16384) {
						errDetail = "response headers too large";
						ok = false;
						break;
					}
					continue;
				}
				size_t statusEnd = headerBuf.find("\r\n");
				statusLine = headerBuf.substr(0, statusEnd);
				// Status code is the token after the first space, covering
				// both "HTTP/1.1 200 OK" and shoutcast's "ICY 200 OK".
				size_t sp = statusLine.find(' ');
				if (sp != std::string::npos)
					statusCode = atoi(statusLine.c_str() + sp + 1);
				location = HttpClient::ExtractHeader(headerBuf.substr(0, end), "location");
				leftover = headerBuf.substr(end + 4);
				gotHeaders = true;
				break;
			}
		}

		// A 3xx carrying a Location: drop this connection and follow it.
		if (ok && gotHeaders && statusCode >= 300 && statusCode < 400
			&& !location.empty() && redirect < kMaxRedirects) {
			{
				BAutolock lock(fRequestLock);
				fSsl = NULL;
				fSocket = NULL;
			}
			if (ssl != NULL)
				SSL_free(ssl);
			if (ctx != NULL)
				SSL_CTX_free(ctx);
			delete socket;
			url = HttpClient::ResolveRedirect(url, location);
			continue;
		}

		// A 200 (or "ICY 200"): stream the body until stopped or EOF. These
		// icecast/AIS stations hold the connection open and push bytes
		// forever, with no Content-Length or chunked framing on the audio.
		if (ok && gotHeaders && statusCode == 200) {
			if (!leftover.empty())
				WriteChunk(leftover.data(), leftover.size());
			char chunk[4096];
			while (atomic_get(&fStopRequested) == 0) {
				int n = ssl != NULL
					? SSL_read(ssl, chunk, sizeof(chunk))
					: (int)socket->Read(chunk, sizeof(chunk));
				if (n <= 0)
					break;
				WriteChunk(chunk, n);
			}
			{
				BAutolock lock(fRequestLock);
				fSsl = NULL;
				fSocket = NULL;
			}
			if (ssl != NULL)
				SSL_free(ssl);
			if (ctx != NULL)
				SSL_CTX_free(ctx);
			delete socket;
			return;
		}

		// Anything else (non-2xx/3xx, a 3xx with no Location, or an I/O
		// error) is terminal: clean up and report.
		{
			BAutolock lock(fRequestLock);
			fSsl = NULL;
			fSocket = NULL;
		}
		if (ssl != NULL)
			SSL_free(ssl);
		if (ctx != NULL)
			SSL_CTX_free(ctx);
		delete socket;
		if (errDetail.empty()) {
			errDetail = gotHeaders
				? ("unexpected HTTP status: " + statusLine)
				: "stream failed";
		}
		ReleaseInitOnce(false, errDetail);
		return;
	}

	ReleaseInitOnce(false, "too many redirects");
}

#else // !HAIKU_HAS_OPENSSL

void
HttpAudioIO::RunWorkerUrlRequest()
{
	// Some Haiku SDKs (the legacy x86/gcc2 secondary arch) declare BOTH
	// BUrl(const char*, bool = true) and BUrl(const char*), making a
	// single-argument call ambiguous - others (the primary x86_64/gcc13
	// SDK) only have the single-argument form, where a second bool
	// argument is a hard error. HAIKU_BURL_HAS_BOOL_CTOR is set by the
	// Makefile per-SDK - see its comment.
#ifdef HAIKU_BURL_HAS_BOOL_CTOR
	BUrl parsedUrl(fUrl.c_str(), true);
#else
	BUrl parsedUrl(fUrl.c_str());
#endif
	if (!parsedUrl.IsValid()) {
		ReleaseInitOnce(false, "invalid stream URL");
		return;
	}

	Sink sink(this);
	BUrlRequest* request = BUrlProtocolRoster::MakeRequest(parsedUrl, &sink);
	if (request == NULL) {
		ReleaseInitOnce(false, "failed to create request");
		return;
	}

	{
		BAutolock lock(fRequestLock);
		fRequest = request;
	}

	thread_id requestThread = request->Run();
	if (requestThread < 0) {
		ReleaseInitOnce(false, "failed to start request");
		BAutolock lock(fRequestLock);
		fRequest = NULL;
		delete request;
		return;
	}

	status_t exitValue = B_OK;
	wait_for_thread(requestThread, &exitValue);

	if (!fInitSucceeded) {
		const BHttpResult& httpResult
			= static_cast<const BHttpResult&>(request->Result());
		char detail[64];
		snprintf(detail, sizeof(detail), "HTTP status %ld", (long)httpResult.StatusCode());
		ReleaseInitOnce(false, detail);
	}

	{
		BAutolock lock(fRequestLock);
		fRequest = NULL;
	}
	delete request;
}

#endif // HAIKU_HAS_OPENSSL
