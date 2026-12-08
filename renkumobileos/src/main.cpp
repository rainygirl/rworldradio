// R World Radio for RenkuMobileOS: the RenkuOS player's engine (../renkuos/src)
// with a phone interface in the Renku Mobile design.

#include <Application.h>
#include <Messenger.h>
#include <Roster.h>

#include "RadioWindow.h"

static const char* kSignature = "application/x-vnd.RWorldRadio-Radio";

class App : public BApplication {
public:
	App()
		:
		BApplication(kSignature),
		fWindow(NULL)
	{
	}

	void ReadyToRun()
	{
		fWindow = new RadioWindow();
		fWindow->Show();
	}

	void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case RadioWindow::kMsgShow:
			case B_SILENT_RELAUNCH:
				if (fWindow != NULL)
					fWindow->PostMessage(RadioWindow::kMsgShow);
				break;
			default:
				BApplication::MessageReceived(message);
		}
	}

private:
	RadioWindow* fWindow;
};

int
main()
{
	// Launched again from the launcher (the binary carries no single-launch
	// flag): bring the running one to the front instead.
	if (be_roster->IsRunning(kSignature)) {
		BMessenger running(kSignature);
		if (running.SendMessage(RadioWindow::kMsgShow) == B_OK)
			return 0;
	}

	App app;
	app.Run();
	return 0;
}
