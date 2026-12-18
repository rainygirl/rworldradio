#include "RadioPlayer.h"

#include <MediaFile.h>
#include <MediaTrack.h>
#include <Message.h>
#include <OS.h>
#include <SoundPlayer.h>
#include <Url.h>

#include <Autolock.h>

#include <pthread.h>
#include <sys/time.h>
#include <syslog.h>

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "HlsAdapterIO.h"
#include "HttpAudioIO.h"
#include "NetworkFetch.h"

#ifdef RWORLDRADIO_EMBEDDED_MP3
#include "AacStreamDecoder.h"
#include "Mp3StreamDecoder.h"
#include "StreamSniffer.h"
#endif

namespace {

// Trims trailing CR/LF/whitespace from a Tune.ashx text response, which is
// just the resolved stream URL on its own line.
std::string
TrimTrailing(const std::string& in)
{
	size_t end = in.size();
	while (end > 0 && isspace(static_cast<unsigned char>(in[end - 1])))
		end--;
	return in.substr(0, end);
}

// BMediaFile(BUrl) - via Haiku's own http_streamer add-on - only handles a
// plain progressive HTTP body, not HLS's playlist-of-segments scheme (no
// media add-on for that ships with Haiku at all). Stations whose stream is
// an .m3u8 playlist (common for broadcasters like the BBC, who moved their
// public endpoints to HLS-only some years ago) need HlsAdapterIO instead.
bool
IsHlsUrl(const std::string& url)
{
	std::string path = url;
	size_t query = path.find('?');
	if (query != std::string::npos)
		path.resize(query);
	if (path.size() < 5)
		return false;
	std::string suffix = path.substr(path.size() - 5);
	for (size_t i = 0; i < suffix.size(); i++)
		suffix[i] = static_cast<char>(tolower(static_cast<unsigned char>(suffix[i])));
	return suffix == ".m3u8";
}

bool
IsHttpsUrl(const std::string& url)
{
	if (url.size() < 8)
		return false;
	std::string scheme = url.substr(0, 8);
	for (size_t i = 0; i < scheme.size(); i++)
		scheme[i] = static_cast<char>(tolower(static_cast<unsigned char>(scheme[i])));
	return scheme == "https://";
}

size_t
BytesPerSample(uint32 format)
{
	switch (format) {
		case media_raw_audio_format::B_AUDIO_FLOAT:
		case media_raw_audio_format::B_AUDIO_INT:
			return 4;
		case media_raw_audio_format::B_AUDIO_SHORT:
			return 2;
		case media_raw_audio_format::B_AUDIO_UCHAR:
		case media_raw_audio_format::B_AUDIO_CHAR:
			return 1;
		default:
			return 4;
	}
}

// Peak absolute amplitude across one played buffer, normalized to 0.0-1.0,
// for the simple level meter next to the "Now Playing" status. Cheap
// enough to run on every buffer (a few thousand samples at most) without
// needing any dedicated metering support from BSoundPlayer/Haiku.
float
PeakLevel(const void* buffer, size_t sampleCount, uint32 format)
{
	float peak = 0;
	switch (format) {
		case media_raw_audio_format::B_AUDIO_FLOAT:
		{
			const float* samples = static_cast<const float*>(buffer);
			for (size_t i = 0; i < sampleCount; i++) {
				float v = fabsf(samples[i]);
				if (v > peak)
					peak = v;
			}
			break;
		}
		case media_raw_audio_format::B_AUDIO_SHORT:
		{
			const int16* samples = static_cast<const int16*>(buffer);
			for (size_t i = 0; i < sampleCount; i++) {
				float v = fabsf(samples[i] / 32768.0f);
				if (v > peak)
					peak = v;
			}
			break;
		}
		case media_raw_audio_format::B_AUDIO_INT:
		{
			const int32* samples = static_cast<const int32*>(buffer);
			for (size_t i = 0; i < sampleCount; i++) {
				float v = fabsf(samples[i] / 2147483648.0f);
				if (v > peak)
					peak = v;
			}
			break;
		}
		case media_raw_audio_format::B_AUDIO_UCHAR:
		{
			const uint8* samples = static_cast<const uint8*>(buffer);
			for (size_t i = 0; i < sampleCount; i++) {
				float v = fabsf((static_cast<int>(samples[i]) - 128) / 128.0f);
				if (v > peak)
					peak = v;
			}
			break;
		}
		default:
			break;
	}
	return peak > 1.0f ? 1.0f : peak;
}

// IEEE-754 bit-pattern round trip so a float can be stored/loaded with
// Haiku's atomic_set()/atomic_get() (int32-only, no std::atomic pre-C++11).
int32
FloatToBits(float v)
{
	int32 bits;
	memcpy(&bits, &v, sizeof(bits));
	return bits;
}

float
BitsToFloat(int32 bits)
{
	float v;
	memcpy(&v, &bits, sizeof(v));
	return v;
}

} // namespace

// BMediaFile(const BUrl&) hands the URL to Haiku's own Streamer add-on
// system (e.g. the http_streamer add-on, built on BAdapterIO) - the same
// mechanism Haiku's own MediaPlayer uses for internet radio. This matters:
// a hand-rolled BDataIO/BPositionIO subclass doesn't report the flags
// (B_MEDIA_STREAMING, size-known-after-headers, etc.) the format sniffer
// needs, and reader plugins silently refuse to even try ("no handler")
// even when the underlying bytes are perfectly valid MP3/AAC. Letting
// BMediaFile drive the network I/O itself sidesteps that entirely.
//
// That add-on only speaks plain http:// though - confirmed by hand against
// several live stations that offer both an http:// and an https:// URL for
// the same stream: the http:// one opens fine, the https:// one comes back
// B_MEDIA_NO_HANDLER every time. So https:// direct URLs go through
// HttpAudioIO instead (also a BAdapterIO, so it reports the same flags),
// which fetches over the Network Kit's own BUrlRequest - the same one
// NetworkFetch already uses successfully for https - the same way
// HlsAdapterIO does for HLS.
struct RadioPlayer::Session {
	BMediaFile* mediaFile;
	BMediaTrack* track;
	BSoundPlayer* soundPlayer;

	// Only set for HLS stations. BMediaFile(BDataIO*) does NOT take
	// ownership of the source the way BMediaFile(BUrl)/BMediaFile(entry_ref)
	// do (confirmed in Haiku's MediaFile.cpp: fDeleteSource is only set to
	// true for those two, never for the raw-BDataIO* constructor) - so
	// unlike mediaFile, this needs to be deleted here, not by BMediaFile.
	HlsAdapterIO* hlsIo;

	// Only set for https:// direct (non-HLS) stations - see the comment
	// above. Same ownership rules as hlsIo.
	HttpAudioIO* httpIo;

#ifdef RWORLDRADIO_EMBEDDED_MP3
	// Set instead of mediaFile/track on builds with no Media Kit decoder
	// plugins (the arm64 bootstrap image): decodes the stream straight from
	// httpIo in-process. Exactly one of these is non-NULL, chosen by sniffing
	// the first bytes. Both read through sniffIo, which replays the sniffed
	// prefix ahead of httpIo, so all three are deleted before httpIo below.
	Mp3StreamDecoder* mp3Decoder;
	AacStreamDecoder* aacDecoder;
	PrefixedDataIO* sniffIo;
#endif

	std::string stationName;

#ifdef RWORLDRADIO_EMBEDDED_MP3
	// Decoded PCM between the decode thread and BSoundPlayer's buffer
	// thread. The decode thread is the only one that waits for the network;
	// PlayBufferProc only copies from here, so a late byte from the station
	// costs nothing as long as this ring has some left. After running dry it
	// fills back up to prebuffer bytes before playing again (one clean gap
	// instead of a stutter).
	uint8* pcm;
	size_t pcmSize;
	size_t pcmRead;
	size_t pcmFill;
	size_t prebuffer;
	size_t frameSize;
	bool buffering;
	int32 underruns;
	pthread_mutex_t pcmLock;
	pthread_cond_t pcmCond;
	thread_id decodeThread;
#endif

	// for reconnecting when the station drops the stream
	RadioPlayer* owner;
	uint64 generation;
	Station station;

	int32 stop;

	// Set once the session plays (MarkPlaying); from then on lastAudio is
	// the system_time() of the last buffer that had audio in it, which the
	// watch thread compares with now to see a stalled stream.
	int32 playing;
	int64 lastAudio;

	// Updated on every PlayBufferProc call, polled from the UI thread via
	// RadioPlayer::CurrentLevel() for the level meter - an IEEE-754 bit
	// pattern read/written via atomic_set()/atomic_get() (see FloatToBits/
	// BitsToFloat above).
	int32 levelBits;

	Session()
		:
		mediaFile(NULL),
		track(NULL),
		soundPlayer(NULL),
		hlsIo(NULL),
		httpIo(NULL),
#ifdef RWORLDRADIO_EMBEDDED_MP3
		mp3Decoder(NULL),
		aacDecoder(NULL),
		sniffIo(NULL),
		pcm(NULL),
		pcmSize(0),
		pcmRead(0),
		pcmFill(0),
		prebuffer(0),
		frameSize(0),
		buffering(true),
		underruns(0),
		decodeThread(-1),
#endif
		owner(NULL),
		generation(0),
		stop(0),
		playing(0),
		lastAudio(0),
		levelBits(0)
	{
#ifdef RWORLDRADIO_EMBEDDED_MP3
		pthread_mutex_init(&pcmLock, NULL);
		pthread_cond_init(&pcmCond, NULL);
#endif
	}

	// Makes every thread working for this session stop waiting: the
	// decoders, the network worker, the decode thread. Called as soon as
	// the session is replaced, ahead of the (detached) teardown.
	void RequestStop()
	{
		atomic_set(&stop, 1);
#ifdef RWORLDRADIO_EMBEDDED_MP3
		if (mp3Decoder != NULL)
			mp3Decoder->RequestStop();
		if (aacDecoder != NULL)
			aacDecoder->RequestStop();
		pthread_mutex_lock(&pcmLock);
		pthread_cond_broadcast(&pcmCond);
		pthread_mutex_unlock(&pcmLock);
#endif
		if (httpIo != NULL)
			httpIo->RequestStop();
	}

	~Session()
	{
		RequestStop();
#ifdef RWORLDRADIO_EMBEDDED_MP3
		if (decodeThread >= 0) {
			status_t exitValue;
			wait_for_thread(decodeThread, &exitValue);
		}
#endif
		// BSoundPlayer::Stop() blocks until its play thread is idle, so this
		// is safe to do before releasing the track it was reading from.
		if (soundPlayer != NULL)
			soundPlayer->Stop();
		delete soundPlayer;
		soundPlayer = NULL;

		if (mediaFile != NULL && track != NULL)
			mediaFile->ReleaseTrack(track);
		track = NULL;
		delete mediaFile; // must go before hlsIo/httpIo - it reads from them
		mediaFile = NULL;
#ifdef RWORLDRADIO_EMBEDDED_MP3
		// Decoders read through sniffIo, which reads httpIo: tear down in
		// that order so nothing is left reading a freed source.
		delete mp3Decoder;
		mp3Decoder = NULL;
		delete aacDecoder;
		aacDecoder = NULL;
		delete sniffIo;
		sniffIo = NULL;
#endif
		delete hlsIo;
		hlsIo = NULL;
		delete httpIo;
		httpIo = NULL;
#ifdef RWORLDRADIO_EMBEDDED_MP3
		delete[] pcm;
		pthread_cond_destroy(&pcmCond);
		pthread_mutex_destroy(&pcmLock);
#endif
	}
};

RadioPlayer::SessionPtr::SessionPtr()
	:
	fSession(NULL),
	fRefCount(NULL)
{
}

RadioPlayer::SessionPtr::SessionPtr(Session* session)
	:
	fSession(session),
	fRefCount(session != NULL ? new int32(1) : NULL)
{
}

RadioPlayer::SessionPtr::SessionPtr(const SessionPtr& other)
	:
	fSession(other.fSession),
	fRefCount(other.fRefCount)
{
	Acquire();
}

RadioPlayer::SessionPtr&
RadioPlayer::SessionPtr::operator=(const SessionPtr& other)
{
	if (this != &other) {
		Release();
		fSession = other.fSession;
		fRefCount = other.fRefCount;
		Acquire();
	}
	return *this;
}

RadioPlayer::SessionPtr::~SessionPtr()
{
	Release();
}

void
RadioPlayer::SessionPtr::Acquire()
{
	if (fRefCount != NULL)
		atomic_add(fRefCount, 1);
}

void
RadioPlayer::SessionPtr::Release()
{
	// atomic_add() returns the value from BEFORE the add, so a result of 1
	// means this was the last outstanding reference.
	if (fRefCount != NULL && atomic_add(fRefCount, -1) == 1) {
		delete fSession;
		delete fRefCount;
	}
	fSession = NULL;
	fRefCount = NULL;
}

void
RadioPlayer::SessionPtr::Reset()
{
	Release();
}

namespace {

struct SetupArgs {
	RadioPlayer* self;
	RadioPlayer::SessionPtr* session;
	Station station;
	uint64 generation;

	SetupArgs(RadioPlayer* s, RadioPlayer::SessionPtr* sess,
		const Station& st, uint64 gen)
		:
		self(s),
		session(sess),
		station(st),
		generation(gen)
	{
	}
};

struct TeardownArgs {
	RadioPlayer::SessionPtr* session;

	explicit TeardownArgs(RadioPlayer::SessionPtr* s) : session(s) {}
};

} // namespace

namespace {

// No audio for this long from a session that was playing: the stream is
// taken for lost (a station that drops the connection, a network that went
// away under an open socket). Long enough for a slow HLS segment.
const bigtime_t kStallTimeout = 8000000;

// Playing this long after a reconnect counts as back: the next loss starts
// the backoff from 1 s again. Shorter than that, a station that plays a
// moment and drops again keeps backing off instead of being hammered.
const bigtime_t kSteadyTime = 20000000;

// Seconds to wait before reconnect attempt 1, 2, 3, ...: 1, 2, 4, 8, 16,
// then 30 s for as long as it takes.
int32
BackoffSeconds(int32 attempt)
{
	static const int32 kSteps[] = { 1, 2, 4, 8, 16 };
	if (attempt < 1)
		attempt = 1;
	if (attempt <= 5)
		return kSteps[attempt - 1];
	return 30;
}

} // namespace

RadioPlayer::RadioPlayer(const BMessenger& statusTarget)
	:
	fStatusTarget(statusTarget),
	fGeneration(0),
	fActive(false),
	fHasPlayed(false),
	fAttempt(0),
	fRetryAt(0),
	fPlayingSince(0),
	fWatchThread(-1),
	fQuit(0)
{
	fWatchThread = spawn_thread(&RadioPlayer::WatchThreadEntry,
		"radio-watch", B_LOW_PRIORITY, this);
	if (fWatchThread >= 0)
		resume_thread(fWatchThread);
}

RadioPlayer::~RadioPlayer()
{
	Stop();
	atomic_set(&fQuit, 1);
	if (fWatchThread >= 0) {
		status_t exitValue;
		wait_for_thread(fWatchThread, &exitValue);
	}
}

bool
RadioPlayer::IsCurrent(uint64 generation)
{
	BAutolock lock(fMutex);
	return generation == fGeneration;
}

void
RadioPlayer::EmitStatus(State state, const std::string& stationName,
	const std::string& detail)
{
	BMessage msg(kStatusMessage);
	msg.AddInt32("state", static_cast<int32>(state));
	msg.AddString("station", stationName.c_str());
	msg.AddString("detail", detail.c_str());
	fStatusTarget.SendMessage(&msg);
}

void
RadioPlayer::EmitReconnecting(const std::string& stationName,
	const std::string& reason, int32 attempt, int32 retryIn)
{
	BMessage msg(kStatusMessage);
	msg.AddInt32("state", static_cast<int32>(kConnecting));
	msg.AddString("station", stationName.c_str());
	msg.AddString("detail", reason.c_str());
	msg.AddBool("reconnecting", true);
	msg.AddInt32("attempt", attempt);
	msg.AddInt32("retry_in", retryIn);
	fStatusTarget.SendMessage(&msg);
}

void
RadioPlayer::DetachTeardown(SessionPtr session)
{
	if (!session)
		return;
	TeardownArgs* args = new TeardownArgs(new SessionPtr(session));
	thread_id t = spawn_thread(&RadioPlayer::TeardownThreadEntry,
		"radio-teardown", B_NORMAL_PRIORITY, args);
	if (t < 0) {
		// Extremely unlikely; fall back to a blocking teardown right here
		// rather than leaking the session.
		delete args->session;
		delete args;
		return;
	}
	resume_thread(t);
}

status_t
RadioPlayer::TeardownThreadEntry(void* cookie)
{
	TeardownArgs* args = static_cast<TeardownArgs*>(cookie);
	args->session->Reset();
	delete args->session;
	delete args;
	return B_OK;
}

void
RadioPlayer::Play(const Station& station)
{
	{
		BAutolock lock(fMutex);
		fStation = station;
		fActive = true;
		fHasPlayed = false;
		fAttempt = 0;
		fRetryAt = 0;
	}
	StartSession(station, false, 0);
}

void
RadioPlayer::StartSession(const Station& station, bool reconnecting,
	int32 attempt)
{
	SessionPtr session(new Session());
	session->stationName = station.name;
	session->owner = this;
	session->station = station;

	SessionPtr old;
	uint64 generation;
	{
		BAutolock lock(fMutex);
		old = fSession;
		fSession = session;
		generation = ++fGeneration;
	}
	session->generation = generation;
	if (old)
		old->RequestStop();
	DetachTeardown(old);

	if (reconnecting)
		EmitReconnecting(station.name, "", attempt, 0);
	else
		EmitStatus(kConnecting, station.name, "");

	SessionPtr* sessionHolder = new SessionPtr(session);
	SetupArgs* args = new SetupArgs(this, sessionHolder, station, generation);
	thread_id t = spawn_thread(&RadioPlayer::SetupThreadEntry, "radio-setup",
		B_NORMAL_PRIORITY, args);
	if (t < 0) {
		delete sessionHolder;
		delete args;
		SetupFailed(generation, station.name, "failed to start setup thread");
		return;
	}
	resume_thread(t);
}

void
RadioPlayer::Stop()
{
	SessionPtr old;
	bool wasActive;
	{
		BAutolock lock(fMutex);
		old = fSession;
		fSession.Reset();
		++fGeneration;
		wasActive = fActive;
		fActive = false;
		fRetryAt = 0;
	}
	if (old) {
		old->RequestStop();
		DetachTeardown(old);
	}
	if (old || wasActive)
		EmitStatus(kStopped, "", "");
}

void
RadioPlayer::NetworkChanged()
{
	BAutolock lock(fMutex);
	if (!fActive || fRetryAt == 0)
		return;
	// give DHCP and the route a moment
	bigtime_t soon = system_time() + 1000000;
	if (fRetryAt > soon) {
		fRetryAt = soon;
		syslog(LOG_INFO, "rworldradio: network changed, reconnecting now");
	}
}

/*!	Marks the session as playing - from now on a stall is a lost stream -
	unless it has been replaced meanwhile. Returns whether it is current.
*/
bool
RadioPlayer::MarkPlaying(SessionPtr session, uint64 generation)
{
	BAutolock lock(fMutex);
	if (generation != fGeneration)
		return false;
	bigtime_t now = system_time();
	fHasPlayed = true;
	fPlayingSince = now;
	atomic_set64(&session->lastAudio, now);
	atomic_set(&session->playing, 1);
	return true;
}

/*!	A connection attempt failed. The first one for a station the user just
	picked is an error; one to get a station back that has played is just
	another lost connection, tried again after the backoff.
*/
void
RadioPlayer::SetupFailed(uint64 generation, const std::string& stationName,
	const std::string& detail)
{
	bool reconnect;
	{
		BAutolock lock(fMutex);
		if (generation != fGeneration)
			return;
		reconnect = fHasPlayed && fActive;
		if (!reconnect) {
			fActive = false;
			fRetryAt = 0;
		}
	}
	if (reconnect)
		ConnectionLost(generation, detail);
	else
		EmitStatus(kError, stationName, detail);
}

/*!	The session of this generation lost its stream, or could not get it
	back: tear it down and schedule the next try.
*/
void
RadioPlayer::ConnectionLost(uint64 generation, const std::string& reason)
{
	SessionPtr old;
	std::string name;
	int32 attempt;
	int32 delay;
	{
		BAutolock lock(fMutex);
		if (generation != fGeneration || !fActive)
			return;
		old = fSession;
		fSession.Reset();
		++fGeneration;
		attempt = ++fAttempt;
		delay = BackoffSeconds(attempt);
		fRetryAt = system_time() + (bigtime_t)delay * 1000000;
		name = fStation.name;
	}
	if (old) {
		old->RequestStop();
		DetachTeardown(old);
	}
	syslog(LOG_INFO, "rworldradio: connection lost (%s), reconnect %d in %d s",
		reason.c_str(), (int)attempt, (int)delay);
	EmitReconnecting(name, reason, attempt, delay);
}

status_t
RadioPlayer::WatchThreadEntry(void* cookie)
{
	RadioPlayer* self = static_cast<RadioPlayer*>(cookie);
	while (atomic_get(&self->fQuit) == 0) {
		snooze(200000);
		self->Watch();
	}
	return B_OK;
}

void
RadioPlayer::Watch()
{
	// decide under the lock, act without it: both actions send messages
	// to the window, whose thread takes this lock for the level meter
	enum { kNothing, kRetry, kLost } action = kNothing;
	Station station;
	int32 attempt = 0;
	uint64 generation = 0;
	{
		BAutolock lock(fMutex);
		if (!fActive)
			return;
		bigtime_t now = system_time();
		if (fRetryAt != 0) {
			if (now >= fRetryAt) {
				fRetryAt = 0;
				action = kRetry;
				station = fStation;
				attempt = fAttempt;
			}
		} else if (fSession && atomic_get(&fSession->playing) != 0) {
			if (fAttempt > 0 && now - fPlayingSince > kSteadyTime)
				fAttempt = 0;
			if (now - atomic_get64(&fSession->lastAudio) > kStallTimeout) {
				action = kLost;
				generation = fGeneration;
			}
		}
	}
	if (action == kRetry)
		StartSession(station, true, attempt);
	else if (action == kLost)
		ConnectionLost(generation, "no audio from the station");
}

status_t
RadioPlayer::SetupThreadEntry(void* cookie)
{
	SetupArgs* args = static_cast<SetupArgs*>(cookie);
	RadioPlayer* self = args->self;
	SessionPtr session = *args->session;
	Station station = args->station;
	uint64 generation = args->generation;
	delete args->session;
	delete args;

	self->RunSetup(session, station, generation);
	return B_OK;
}

void
RadioPlayer::RunSetup(SessionPtr session, Station station, uint64 generation)
{
	if (!IsCurrent(generation))
		return;

	std::string streamUrl = station.PlaybackUrl();
	if (station.needsTuneInResolve) {
		// TuneIn's browse listings only ever give a Tune.ashx resolver link,
		// never a directly playable stream - resolve it to the real URL
		// first. The response is just the URL as plain text.
		NetworkFetch::Result resolved = NetworkFetch::Get(streamUrl);
		if (!resolved.ok) {
			if (IsCurrent(generation)) {
				SetupFailed(generation, station.name,
					"could not resolve TuneIn stream: " + resolved.error);
			}
			return;
		}
		streamUrl = TrimTrailing(resolved.body);
	}

	if (!IsCurrent(generation))
		return;

#ifdef RWORLDRADIO_EMBEDDED_MP3
	// No Media Kit decoder plugins in this image (arm64 bootstrap): decode
	// the stream in-process with the embedded MP3 decoder instead of handing
	// it to BMediaFile, which would return B_MEDIA_NO_HANDLER. HttpAudioIO is
	// the byte source for both http:// and https:// (its BUrlRequest fallback
	// handles plain http here; https needs OpenSSL, which this build lacks).
	// HLS is left to the BMediaFile path below - its playlist/segment handling
	// isn't covered by this decoder.
	if (!IsHlsUrl(streamUrl)) {
		session->httpIo = new HttpAudioIO(streamUrl, true);
		status_t openErr = session->httpIo->Open();
		if (openErr != B_OK) {
			std::string reason = session->httpIo->InitError();
			char detail[220];
			snprintf(detail, sizeof(detail), "could not open stream: %s (0x%08lx)%s%s",
				strerror(openErr), (long)openErr,
				reason.empty() ? "" : " - ", reason.c_str());
			delete session->httpIo;
			session->httpIo = NULL;
			if (IsCurrent(generation))
				SetupFailed(generation, station.name, detail);
			return;
		}

		// Pick the decoder by looking at the stream's first bytes rather than
		// trusting the URL or a Content-Type: stations mislabel both, and the
		// two formats are cheap to tell apart (see StreamSniffer). The bytes
		// consumed while sniffing are replayed through sniffIo so whichever
		// decoder runs still sees the stream from the beginning.
		std::string prefix;
		StreamSniffer::Format detected
			= StreamSniffer::Sniff(session->httpIo, prefix);
		session->sniffIo = new PrefixedDataIO(prefix, session->httpIo);

		status_t decErr = B_ERROR;
		if (detected == StreamSniffer::kAacAdts) {
			session->aacDecoder = new AacStreamDecoder(session->sniffIo);
			decErr = session->aacDecoder->Open();
			if (decErr != B_OK) {
				delete session->aacDecoder;
				session->aacDecoder = NULL;
			}
		} else if (detected == StreamSniffer::kMp3) {
			session->mp3Decoder = new Mp3StreamDecoder(session->sniffIo);
			decErr = session->mp3Decoder->Open();
			if (decErr != B_OK) {
				delete session->mp3Decoder;
				session->mp3Decoder = NULL;
			}
		}

		if (decErr != B_OK) {
			if (IsCurrent(generation)) {
				SetupFailed(generation, station.name, detected == StreamSniffer::kUnknown
					? "unrecognised audio format (embedded decoders handle "
						"MP3 and AAC)"
					: "could not decode audio stream");
			}
			return;
		}

		if (!IsCurrent(generation))
			return;

		media_raw_audio_format format = session->aacDecoder != NULL
			? session->aacDecoder->Format() : session->mp3Decoder->Format();

		session->frameSize = BytesPerSample(format.format) * format.channel_count;
		size_t second = (size_t)format.frame_rate * session->frameSize;
		if (session->frameSize == 0 || second == 0) {
			if (IsCurrent(generation))
				SetupFailed(generation, station.name, "could not decode audio stream");
			return;
		}
		session->pcmSize = 6 * second;
		session->prebuffer = second * 3 / 2;
		session->pcm = new uint8[session->pcmSize];
		session->decodeThread = spawn_thread(&RadioPlayer::DecodeThreadEntry,
			"radio-decode", B_DISPLAY_PRIORITY, session.Get());
		if (session->decodeThread < 0) {
			if (IsCurrent(generation))
				SetupFailed(generation, station.name, "could not start the decoder");
			return;
		}
		resume_thread(session->decodeThread);

		BSoundPlayer* player = new BSoundPlayer(&format, station.name.c_str(),
			&RadioPlayer::PlayBufferProc, NULL, session.Get());
		if (player->InitCheck() != B_OK) {
			delete player;
			if (IsCurrent(generation))
				SetupFailed(generation, station.name, "could not open audio output");
			return;
		}
		session->soundPlayer = player;

		if (!IsCurrent(generation))
			return; // superseded while buffering; let it be torn down

		player->SetVolume(1.0);
		player->Start();
		player->SetHasData(true);
		if (MarkPlaying(session, generation))
			EmitStatus(kPlaying, station.name, "");
		return;
	}
#endif // RWORLDRADIO_EMBEDDED_MP3

	if (IsHlsUrl(streamUrl)) {
		session->hlsIo = new HlsAdapterIO(streamUrl);
		// BMediaFile(BDataIO*) never calls Open() on an arbitrary source -
		// that only happens automatically inside BMediaFile(BUrl)'s own
		// internal streamer setup. We're bypassing that (there's no add-on
		// for HLS to hand a BUrl to), so Open() - which starts the worker
		// thread and blocks until the first segment is decoded or the
		// stream fails - has to be called explicitly here.
		status_t openErr = session->hlsIo->Open();
		if (openErr != B_OK) {
			std::string reason = session->hlsIo->InitError();
			char detail[220];
			snprintf(detail, sizeof(detail), "could not open HLS stream: %s (0x%08lx)%s%s",
				strerror(openErr), (long)openErr,
				reason.empty() ? "" : " - ", reason.c_str());
			delete session->hlsIo;
			session->hlsIo = NULL;
			if (IsCurrent(generation))
				SetupFailed(generation, station.name, detail);
			return;
		}
		session->mediaFile = new BMediaFile(session->hlsIo);
	} else if (IsHttpsUrl(streamUrl)) {
		session->httpIo = new HttpAudioIO(streamUrl);
		// Same reasoning as the HLS branch above - BMediaFile(BDataIO*)
		// never Opens() an arbitrary source itself, so that (which starts
		// the worker thread and blocks until the first bytes arrive or the
		// request fails) has to happen explicitly here.
		status_t openErr = session->httpIo->Open();
		if (openErr != B_OK) {
			std::string reason = session->httpIo->InitError();
			char detail[220];
			snprintf(detail, sizeof(detail), "could not open stream: %s (0x%08lx)%s%s",
				strerror(openErr), (long)openErr,
				reason.empty() ? "" : " - ", reason.c_str());
			delete session->httpIo;
			session->httpIo = NULL;
			if (IsCurrent(generation))
				SetupFailed(generation, station.name, detail);
			return;
		}
		session->mediaFile = new BMediaFile(session->httpIo);
	} else {
		// Some Haiku SDKs (the legacy x86/gcc2 secondary arch) declare BOTH
		// BUrl(const char*, bool = true) and BUrl(const char*), making a
		// single-argument call ambiguous - others (the primary x86_64/gcc13
		// SDK) only have the single-argument form, where a second bool
		// argument is a hard error. HAIKU_BURL_HAS_BOOL_CTOR is set by the
		// Makefile per-SDK - see its comment.
#ifdef HAIKU_BURL_HAS_BOOL_CTOR
		BUrl url(streamUrl.c_str(), true);
#else
		BUrl url(streamUrl.c_str());
#endif
		if (!url.IsValid()) {
			if (IsCurrent(generation))
				SetupFailed(generation, station.name, "invalid stream URL");
			return;
		}
		session->mediaFile = new BMediaFile(url);
	}
	status_t initErr = session->mediaFile->InitCheck();
	if (initErr != B_OK) {
		char detail[160];
		snprintf(detail, sizeof(detail), "stream format error: %s (0x%08lx)",
			strerror(initErr), (long)initErr);
		if (IsCurrent(generation))
			SetupFailed(generation, station.name, detail);
		return;
	}

	if (!IsCurrent(generation))
		return;

	int32 trackCount = session->mediaFile->CountTracks();

	BMediaTrack* track = NULL;
	for (int32 i = 0; i < trackCount; i++) {
		BMediaTrack* candidate = session->mediaFile->TrackAt(i);
		if (candidate == NULL)
			continue;
		media_format format;
		memset(&format, 0, sizeof(format));
		status_t encErr = candidate->EncodedFormat(&format);
		if (encErr == B_OK && format.IsAudio()) {
			track = candidate;
			break;
		}
		session->mediaFile->ReleaseTrack(candidate);
	}
	if (track == NULL) {
		if (IsCurrent(generation))
			SetupFailed(generation, station.name, "no audio track in stream");
		return;
	}
	session->track = track;

	media_format requested;
	memset(&requested, 0, sizeof(requested));
	requested.type = B_MEDIA_RAW_AUDIO;
	status_t decErr = track->DecodedFormat(&requested);
	if (decErr != B_OK) {
		if (IsCurrent(generation))
			SetupFailed(generation, station.name, "audio decoder negotiation failed");
		return;
	}

	BSoundPlayer* player = new BSoundPlayer(&requested.u.raw_audio,
		station.name.c_str(), &RadioPlayer::PlayBufferProc, NULL,
		session.Get());
	if (player->InitCheck() != B_OK) {
		delete player;
		if (IsCurrent(generation))
			SetupFailed(generation, station.name, "could not open audio output");
		return;
	}
	session->soundPlayer = player;

	if (!IsCurrent(generation))
		return; // superseded while we were buffering; let it be torn down

	player->SetVolume(1.0);
	player->Start();
	player->SetHasData(true);

	if (MarkPlaying(session, generation))
		EmitStatus(kPlaying, station.name, "");
}

void
RadioPlayer::PlayBufferProc(void* cookie, void* buffer, size_t size,
	const media_raw_audio_format& format)
{
	Session* session = static_cast<Session*>(cookie);
	size_t sampleSize = BytesPerSample(format.format);
	size_t frameSize = sampleSize * format.channel_count;

#ifdef RWORLDRADIO_EMBEDDED_MP3
	bool haveSource = session->mp3Decoder != NULL || session->aacDecoder != NULL
		|| session->track != NULL;
#else
	bool haveSource = session->track != NULL;
#endif
	if (frameSize == 0 || !haveSource) {
		memset(buffer, 0, size);
		atomic_set(&session->levelBits, FloatToBits(0.0f));
		return;
	}

	size_t producedBytes;
#ifdef RWORLDRADIO_EMBEDDED_MP3
	if (session->pcm != NULL) {
		// Only copy what the decode thread has ready: this thread must
		// never wait for the network.
		size_t want = (size / frameSize) * frameSize;
		size_t got = 0;
		pthread_mutex_lock(&session->pcmLock);
		if (session->buffering && session->pcmFill >= session->prebuffer)
			session->buffering = false;
		if (!session->buffering) {
			got = want < session->pcmFill ? want : session->pcmFill;
			got = (got / frameSize) * frameSize;
			for (size_t done = 0; done < got;) {
				size_t run = session->pcmSize - session->pcmRead;
				if (run > got - done)
					run = got - done;
				memcpy(static_cast<uint8*>(buffer) + done,
					session->pcm + session->pcmRead, run);
				session->pcmRead = (session->pcmRead + run) % session->pcmSize;
				done += run;
			}
			session->pcmFill -= got;
			if (got < want) {
				session->buffering = true;
				atomic_add(&session->underruns, 1);
				// a live stream comes in at the rate it plays, so the ring
				// never builds up past the prebuffer by itself: after each
				// gap wait for one second more (up to 3/4 of the ring), so
				// the next stall of the network has that much to bridge
				size_t second = session->pcmSize / 6;
				size_t most = session->pcmSize * 3 / 4;
				if (session->prebuffer + second <= most)
					session->prebuffer += second;
				else
					session->prebuffer = most;
			}
		}
		pthread_cond_broadcast(&session->pcmCond);
		pthread_mutex_unlock(&session->pcmLock);
		producedBytes = got;
	} else
#endif
	{
		int64 frameCount = static_cast<int64>(size / frameSize);
		status_t err = session->track->ReadFrames(buffer, &frameCount);
		producedBytes = err == B_OK
			? static_cast<size_t>(frameCount) * frameSize : 0;
	}

	if (producedBytes < size)
		memset(static_cast<char*>(buffer) + producedBytes, 0, size - producedBytes);

	if (producedBytes > 0)
		atomic_set64(&session->lastAudio, system_time());

	size_t producedSamples = producedBytes / sampleSize;
	atomic_set(&session->levelBits,
		FloatToBits(PeakLevel(buffer, producedSamples, format.format)));
}

#ifdef RWORLDRADIO_EMBEDDED_MP3
namespace {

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

} // namespace
#endif

/*!	Decodes the stream into the session's PCM ring, as far ahead as the ring
	allows. When the station ends the stream (or the connection dies), plays
	the station again (ConnectionLost): a radio should not just fall silent.
*/
status_t
RadioPlayer::DecodeThreadEntry(void* cookie)
{
#ifdef RWORLDRADIO_EMBEDDED_MP3
	Session* session = static_cast<Session*>(cookie);
	bigtime_t started = system_time();
	int32 reportedUnderruns = 0;
	uint8 chunk[8192];

	while (atomic_get(&session->stop) == 0) {
		size_t got = session->aacDecoder != NULL
			? session->aacDecoder->Read(chunk, sizeof(chunk))
			: session->mp3Decoder->Read(chunk, sizeof(chunk));
		got = (got / session->frameSize) * session->frameSize;
		if (got == 0)
			break;

		pthread_mutex_lock(&session->pcmLock);
		size_t done = 0;
		while (done < got && atomic_get(&session->stop) == 0) {
			if (session->pcmFill == session->pcmSize) {
				WaitOn(&session->pcmCond, &session->pcmLock, 100000);
				continue;
			}
			size_t write = (session->pcmRead + session->pcmFill)
				% session->pcmSize;
			size_t run = session->pcmSize - write;
			if (run > session->pcmSize - session->pcmFill)
				run = session->pcmSize - session->pcmFill;
			if (run > got - done)
				run = got - done;
			memcpy(session->pcm + write, chunk + done, run);
			session->pcmFill += run;
			done += run;
		}
		pthread_mutex_unlock(&session->pcmLock);

		int32 underruns = atomic_get(&session->underruns);
		if (underruns != reportedUnderruns) {
			syslog(LOG_INFO, "rworldradio: ran out of audio %d times, "
				"buffering", (int)underruns);
			reportedUnderruns = underruns;
		}
	}

	if (atomic_get(&session->stop) != 0)
		return B_OK;

	// the station ended the stream or the connection died: get it back
	// (ConnectionLost backs off, so a station that keeps failing at once
	// is not hammered)
	syslog(LOG_INFO, "rworldradio: stream ended after %d s",
		(int)((system_time() - started) / 1000000));
	session->owner->ConnectionLost(session->generation, "the stream ended");
#endif
	return B_OK;
}

float
RadioPlayer::CurrentLevel() const
{
	BAutolock lock(fMutex);
	return fSession ? BitsToFloat(atomic_get(&fSession->levelBits)) : 0.0f;
}
