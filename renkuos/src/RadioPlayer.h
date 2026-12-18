#ifndef HAIKU_RADIO_RADIO_PLAYER_H
#define HAIKU_RADIO_RADIO_PLAYER_H

#include <Locker.h>
#include <MediaDefs.h>
#include <Messenger.h>
#include <SupportDefs.h>

#include <string>

#include "Station.h"

// Streams and decodes one internet radio station at a time entirely
// in-process: NetworkStreamIO buffers bytes from a BHttpRequest, BMediaFile
// picks a decoder for them, and BSoundPlayer pulls decoded frames for
// playback. All setup and teardown happens off the caller's thread; status
// changes are reported asynchronously via BMessage so this is safe to drive
// from a BWindow's MessageReceived().
class RadioPlayer {
public:
	static const uint32 kStatusMessage = 'RPst';

	enum State {
		kConnecting,
		kPlaying,
		kStopped,
		kError
	};

	// statusTarget receives kStatusMessage BMessages with:
	//   int32  "state"   - one of the State values above
	//   string "station" - station name (empty when kStopped)
	//   string "detail"  - human-readable error detail (kError), or why the
	//                      connection was lost (a reconnect)
	// and, when the player is getting a lost station back (state is
	// kConnecting then, so a target that knows nothing of reconnecting just
	// shows "connecting"):
	//   bool   "reconnecting" - true
	//   int32  "attempt"      - 1 for the first try after the loss
	//   int32  "retry_in"     - seconds until that try, 0 while it runs
	explicit RadioPlayer(const BMessenger& statusTarget);
	~RadioPlayer();

	// Stops whatever is currently playing (if anything) and starts
	// connecting to the given station. Returns immediately.
	//
	// Once the station has played, a dropped or stalled stream is not an
	// error: the player tears it down and connects to the same station
	// again, waiting 1, 2, 4, 8, 16 and then 30 s between tries, until it
	// plays again or Stop() or another Play() is called. A station that
	// never played (a dead URL) still ends in kError.
	void Play(const Station& station);

	// Stops playback, and any reconnecting. Safe to call when nothing is
	// playing.
	void Stop();

	// The network changed (a B_NETWORK_MONITOR message: link up, address
	// added, Wi-Fi joined). A reconnect that is waiting out its backoff
	// tries again within a second instead.
	void NetworkChanged();

	// Peak amplitude (0.0-1.0) of the most recently played audio buffer, or
	// 0 when nothing is playing. Cheap and thread-safe to poll from the UI
	// thread for a simple level meter - it's just an atomic read.
	float CurrentLevel() const;

	// Opaque; defined in RadioPlayer.cpp. Public only so the free-standing
	// SetupArgs/TeardownArgs helper structs in that .cpp file (not members
	// of RadioPlayer, so private access wouldn't extend to them) can name
	// SessionPtr. The definition itself stays out of this header either way.
	struct Session;

	// Minimal thread-safe reference-counted pointer to a Session, replacing
	// std::shared_ptr (not available pre-C++11) - refcount updates use
	// Haiku's atomic_add() so Play()/Stop() and the setup/teardown threads
	// can safely hand a Session off to each other. The special member
	// functions are declared here but defined in RadioPlayer.cpp, where
	// Session is a complete type (the same reason a Pimpl's unique_ptr needs
	// an out-of-line destructor).
	class SessionPtr {
	public:
		SessionPtr();
		explicit SessionPtr(Session* session);
		SessionPtr(const SessionPtr& other);
		SessionPtr& operator=(const SessionPtr& other);
		~SessionPtr();

		Session* operator->() const { return fSession; }
		Session& operator*() const { return *fSession; }
		Session* Get() const { return fSession; }
		operator bool() const { return fSession != NULL; }
		void Reset();

	private:
		void Acquire();
		void Release();

		Session* fSession;
		int32* fRefCount;
	};

private:
	bool IsCurrent(uint64 generation);
	void EmitStatus(State state, const std::string& stationName,
		const std::string& detail);
	void EmitReconnecting(const std::string& stationName,
		const std::string& reason, int32 attempt, int32 retryIn);
	void DetachTeardown(SessionPtr session);

	void StartSession(const Station& station, bool reconnecting,
		int32 attempt);
	bool MarkPlaying(SessionPtr session, uint64 generation);
	void SetupFailed(uint64 generation, const std::string& stationName,
		const std::string& detail);
	void ConnectionLost(uint64 generation, const std::string& reason);
	void Watch();

	static status_t SetupThreadEntry(void* cookie);
	static status_t TeardownThreadEntry(void* cookie);
	static status_t DecodeThreadEntry(void* cookie);
	static status_t WatchThreadEntry(void* cookie);
	void RunSetup(SessionPtr session, Station station, uint64 generation);
	static void PlayBufferProc(void* cookie, void* buffer, size_t size,
		const media_raw_audio_format& format);

	BMessenger fStatusTarget;
	mutable BLocker fMutex;
	SessionPtr fSession;
	uint64 fGeneration;

	// Reconnecting, all under fMutex. fActive: the user wants fStation to
	// play (Play() until Stop(), or until a first connection fails).
	// fHasPlayed: it has played since that Play(), so losing it means
	// reconnecting. fAttempt: tries since the stream was lost, back to 0
	// once it has played steadily again. fRetryAt: system_time() of the
	// next try, 0 when none is waiting.
	Station fStation;
	bool fActive;
	bool fHasPlayed;
	int32 fAttempt;
	bigtime_t fRetryAt;
	bigtime_t fPlayingSince;

	// Checks the playing session for a stalled stream and starts the
	// waiting reconnects, five times a second.
	thread_id fWatchThread;
	int32 fQuit;
};

#endif
