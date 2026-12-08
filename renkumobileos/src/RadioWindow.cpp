#include "RadioWindow.h"

#include <Application.h>
#include <MessageRunner.h>
#include <Screen.h>

#include <exception>

#include "RadioView.h"
#include "StationCache.h"

RadioWindow::RadioWindow()
	:
	BWindow(BScreen().Frame(), "RWorldRadio", B_NO_BORDER_WINDOW_LOOK,
		B_NORMAL_WINDOW_FEEL, B_NOT_MOVABLE | B_NOT_RESIZABLE
			| B_NOT_ZOOMABLE | B_ASYNCHRONOUS_CONTROLS),
	fPlayer(BMessenger(this)),
	fView(NULL),
	fTicker(NULL)
{
	fView = new RadioView(Bounds(), &fPlayer);
	AddChild(fView);

	// the level meter and the clock
	fTicker = new BMessageRunner(BMessenger(this), new BMessage(kMsgTick),
		100000);

	thread_id thread = spawn_thread(&RadioWindow::LoadThreadEntry,
		"station-load", B_NORMAL_PRIORITY, this);
	if (thread >= 0)
		resume_thread(thread);
	else
		fView->SetLoadError("Could not start loading the stations");
}

RadioWindow::~RadioWindow()
{
	delete fTicker;
}

bool
RadioWindow::QuitRequested()
{
	fPlayer.Stop();
	be_app->PostMessage(B_QUIT_REQUESTED);
	return true;
}

status_t
RadioWindow::LoadThreadEntry(void* cookie)
{
	RadioWindow* window = static_cast<RadioWindow*>(cookie);
	// a malformed country file throws from the JSON parser: never let that
	// out of a thread
	StationCache::LoadResult result;
	try {
		result = StationCache::Load();
	} catch (const std::exception& e) {
		result.ok = false;
		result.error = std::string("Station list damaged: ") + e.what();
	} catch (...) {
		result.ok = false;
		result.error = "Station list damaged";
	}

	BMessage message(kMsgLoadDone);
	message.AddPointer("result", new StationCache::LoadResult(result));
	BMessenger(window).SendMessage(&message);
	return B_OK;
}

void
RadioWindow::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgShow:
			Minimize(false);
			Activate();
			break;

		case kMsgLoadDone:
		{
			StationCache::LoadResult* result = NULL;
			if (message->FindPointer("result",
					reinterpret_cast<void**>(&result)) != B_OK
				|| result == NULL)
				break;
			if (result->ok)
				fView->SetStations(result->byCountry);
			else
				fView->SetLoadError("No station list: " + result->error);
			delete result;
			break;
		}

		case kMsgTick:
			fView->Tick(fPlayer.CurrentLevel());
			break;

		case RadioPlayer::kStatusMessage:
		{
			int32 state = RadioPlayer::kStopped;
			message->FindInt32("state", &state);
			const char* detail = "";
			message->FindString("detail", &detail);
			fView->SetPlayerState(state, detail);
			break;
		}

		default:
			BWindow::MessageReceived(message);
	}
}
