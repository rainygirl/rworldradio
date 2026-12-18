#include "MainWindow.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <exception>

#include <Application.h>
#include <Button.h>
#include <Control.h>
#include <LayoutBuilder.h>
#include <ListView.h>
#include <Message.h>
#include <MessageRunner.h>
#include <NetworkNotifications.h>
#include <OS.h>
#include <ScrollView.h>
#include <StringItem.h>
#include <String.h>
#include <StringView.h>
#include <TextControl.h>

#include "LevelMeterView.h"
#include "StationCache.h"

namespace {

const rgb_color kStarFill = { 250, 186, 20, 255 };
const rgb_color kStarEdge = { 176, 116, 0, 255 };

// A five-pointed star filling the square box: filled gold when starred,
// otherwise only its outline in the given colour. Drawn rather than typed
// so it does not depend on the font having U+2605.
void
DrawStar(BView* view, BRect box, bool starred, rgb_color outline)
{
	BPoint center((box.left + box.right) / 2, (box.top + box.bottom) / 2 + 0.5);
	float outer = std::min(box.Width(), box.Height()) / 2;
	float inner = outer * 0.45f;
	BPoint points[10];
	for (int i = 0; i < 10; i++) {
		float radius = i % 2 == 0 ? outer : inner;
		float angle = (float)(-M_PI / 2 + i * M_PI / 5);
		points[i] = BPoint(center.x + radius * cosf(angle),
			center.y + radius * sinf(angle));
	}
	rgb_color high = view->HighColor();
	if (starred) {
		view->SetHighColor(kStarFill);
		view->FillPolygon(points, 10);
		view->SetHighColor(kStarEdge);
	} else
		view->SetHighColor(outline);
	view->StrokePolygon(points, 10);
	view->SetHighColor(high);
}

float
StarColumnWidth(BRect itemFrame)
{
	return ceilf(itemFrame.Height()) + 4;
}

// A list row with a star in front of its text and, optionally, a second
// text in grey at the right edge (the country, in the Favorites list).
class StarredItem : public BStringItem {
public:
	StarredItem(const char* text, bool starred)
		:
		BStringItem(text),
		fStarred(starred)
	{
	}

	bool IsStarred() const { return fStarred; }
	void SetStarred(bool starred) { fStarred = starred; }
	void SetSecondary(const std::string& text) { fSecondary = text; }

	void DrawItem(BView* owner, BRect frame, bool complete)
	{
		rgb_color low = owner->LowColor();
		rgb_color background = IsSelected()
			? ui_color(B_LIST_SELECTED_BACKGROUND_COLOR)
			: owner->ViewColor();
		if (IsSelected() || complete) {
			owner->SetHighColor(background);
			owner->FillRect(frame);
		}
		owner->SetLowColor(background);

		rgb_color text = ui_color(IsSelected()
			? B_LIST_SELECTED_ITEM_TEXT_COLOR : B_LIST_ITEM_TEXT_COLOR);
		rgb_color faint = mix_color(text, background, 128);

		float column = StarColumnWidth(frame);
		float size = frame.Height() - 6;
		BRect star(frame.left + 4, frame.top + 3, frame.left + 4 + size,
			frame.top + 3 + size);
		DrawStar(owner, star, fStarred, faint);

		BFont font;
		owner->GetFont(&font);
		float baseline = frame.top + BaselineOffset();
		float right = frame.right - 6;
		if (!fSecondary.empty()) {
			float width = font.StringWidth(fSecondary.c_str());
			owner->SetHighColor(faint);
			owner->DrawString(fSecondary.c_str(),
				BPoint(right - width, baseline));
			right -= width + 12;
		}
		BString label(Text());
		font.TruncateString(&label, B_TRUNCATE_END,
			std::max(0.0f, right - (frame.left + column)));
		owner->SetHighColor(text);
		owner->DrawString(label.String(), BPoint(frame.left + column, baseline));
		owner->SetLowColor(low);
	}

private:
	bool fStarred;
	std::string fSecondary;
};

// Carries the full Station struct alongside the BListView row that
// represents it, so invoking a row can hand the station straight to
// RadioPlayer without a separate lookup table.
class StationItem : public StarredItem {
public:
	StationItem(const Station& s, bool starred)
		:
		StarredItem(s.name.c_str(), starred),
		station(s)
	{
	}

	Station station;
};

// The pinned first row of the country list.
class FavoritesItem : public StarredItem {
public:
	FavoritesItem()
		:
		StarredItem("Favorites", true)
	{
	}

	void SetCount(size_t count)
	{
		char text[64];
		snprintf(text, sizeof(text), "Favorites (%lu)", (unsigned long)count);
		SetText(text);
	}
};

// The station list: a click on a row's star stars or unstars it, without
// selecting the row.
class StationListView : public BListView {
public:
	StationListView(const char* name, uint32 toggleWhat)
		:
		BListView(name, B_SINGLE_SELECTION_LIST),
		fToggleWhat(toggleWhat)
	{
	}

	void MouseDown(BPoint where)
	{
		int32 index = IndexOf(where);
		if (index >= 0 && where.x < Bounds().left
				+ StarColumnWidth(ItemFrame(index))) {
			BMessage toggle(fToggleWhat);
			toggle.AddInt32("index", index);
			Window()->PostMessage(&toggle);
			return;
		}
		BListView::MouseDown(where);
	}

private:
	uint32 fToggleWhat;
};

} // namespace

// The star next to the now-playing text: starred or not is its value, a
// click toggles it and sends its message.
class StarControl : public BControl {
public:
	StarControl(const char* name, BMessage* message)
		:
		BControl(name, NULL, message, B_WILL_DRAW | B_NAVIGABLE)
	{
		SetExplicitMinSize(BSize(20, 20));
		SetExplicitMaxSize(BSize(20, 20));
	}

	void AttachedToWindow()
	{
		BControl::AttachedToWindow();
		SetViewColor(B_TRANSPARENT_COLOR);
	}

	void Draw(BRect updateRect)
	{
		BRect bounds = Bounds();
		SetHighColor(Parent() != NULL ? Parent()->ViewColor()
			: ui_color(B_PANEL_BACKGROUND_COLOR));
		FillRect(bounds);
		DrawStar(this, bounds.InsetByCopy(2, 2), Value() == B_CONTROL_ON,
			tint_color(ui_color(B_PANEL_TEXT_COLOR), B_LIGHTEN_1_TINT));
		if (IsFocus()) {
			SetHighColor(ui_color(B_KEYBOARD_NAVIGATION_COLOR));
			StrokeRect(bounds);
		}
	}

	void MouseDown(BPoint where)
	{
		if (IsEnabled())
			Invoke();
	}

	void KeyDown(const char* bytes, int32 numBytes)
	{
		if (numBytes == 1 && (bytes[0] == B_SPACE || bytes[0] == B_ENTER))
			Invoke();
		else
			BControl::KeyDown(bytes, numBytes);
	}
};

namespace {

struct LoadArgs {
	MainWindow* window;

	explicit LoadArgs(MainWindow* w) : window(w) {}
};

// e.g. "MP3 128kbps", "AAC", "128kbps", or "" if neither is known.
// radio-browser uses the literal string "UNKNOWN" for stations whose codec
// it couldn't determine - treat that the same as an empty/unknown codec
// rather than showing the placeholder text to the user.
std::string
FormatCodecBitrate(const Station& station)
{
	std::string text = station.codec == "UNKNOWN" ? "" : station.codec;
	if (station.bitrate > 0) {
		if (!text.empty())
			text += " ";
		char bitrate[16];
		snprintf(bitrate, sizeof(bitrate), "%d", station.bitrate);
		text += std::string(bitrate) + "kbps";
	}
	return text;
}

std::string
ToLower(const std::string& s)
{
	std::string out = s;
	for (size_t i = 0; i < out.size(); i++)
		out[i] = static_cast<char>(tolower(static_cast<unsigned char>(out[i])));
	return out;
}

// Case-insensitive substring match; an empty needle matches everything (no
// filter typed yet).
bool
MatchesFilter(const std::string& haystack, const std::string& lowerNeedle)
{
	return lowerNeedle.empty()
		|| ToLower(haystack).find(lowerNeedle) != std::string::npos;
}

} // namespace

MainWindow::MainWindow()
	:
	BWindow(BRect(80, 80, 780, 580), "R World Radio", B_TITLED_WINDOW,
		B_ASYNCHRONOUS_CONTROLS),
	fCountryListView(NULL),
	fStationListView(NULL),
	fCountryFilterView(NULL),
	fStationFilterView(NULL),
	fStatusView(NULL),
	fStopButton(NULL),
	fNowPlayingView(NULL),
	fFormatView(NULL),
	fLevelMeter(NULL),
	fCurrentStar(NULL),
	fLevelRunner(NULL),
	fShowingFavorites(false),
	fRetryDeadline(0),
	fRetryShown(-1),
	fReconnectAttempt(0),
	fPlayer(BMessenger(this))
{
	fFavorites.Load();

	fCountryListView = new BListView("countries", B_SINGLE_SELECTION_LIST);
	fCountryListView->SetSelectionMessage(new BMessage(kMsgCountrySelected));
	BScrollView* countryScroll = new BScrollView("countryScroll",
		fCountryListView, 0, false, true);

	fStationListView = new StationListView("stations", kMsgToggleFavorite);
	fStationListView->SetInvocationMessage(new BMessage(kMsgStationInvoked));
	BScrollView* stationScroll = new BScrollView("stationScroll",
		fStationListView, 0, false, true);

	// Live, case-insensitive substring filters over the two lists - fire on
	// every keystroke via the modification message (not the invocation
	// message, which would only fire on Enter). No label: the list right
	// below each field already makes clear what typing here narrows down.
	fCountryFilterView = new BTextControl("countryFilter", "", "", NULL);
	fCountryFilterView->SetModificationMessage(new BMessage(kMsgCountryFilterChanged));
	fStationFilterView = new BTextControl("stationFilter", "", "", NULL);
	fStationFilterView->SetModificationMessage(new BMessage(kMsgStationFilterChanged));

	fStopButton = new BButton("stop", "\xE2\x96\xA0" /* U+25A0 BLACK SQUARE */,
		new BMessage(kMsgStopPlayback));
	fCurrentStar = new StarControl("favorite",
		new BMessage(kMsgToggleCurrentFavorite));
	fCurrentStar->SetToolTip("Add to Favorites (Command-D stars the "
		"selected station)");
	fNowPlayingView = new BStringView("nowPlaying", "Stopped");
	fFormatView = new BStringView("format", "");
	fLevelMeter = new LevelMeterView("level");
	fStatusView = new BStringView("status", "Loading stations...");

	BView* countryPanel = BLayoutBuilder::Group<>(B_VERTICAL, B_USE_SMALL_SPACING)
		.Add(fCountryFilterView)
		.Add(countryScroll)
		.View();
	BView* stationPanel = BLayoutBuilder::Group<>(B_VERTICAL, B_USE_SMALL_SPACING)
		.Add(fStationFilterView)
		.Add(stationScroll)
		.View();

	BLayoutBuilder::Group<>(this, B_VERTICAL, 0)
		.AddGroup(B_HORIZONTAL, B_USE_DEFAULT_SPACING)
			.Add(countryPanel, 1)
			.Add(stationPanel, 2)
			.SetInsets(B_USE_WINDOW_INSETS)
		.End()
		.AddGroup(B_HORIZONTAL, B_USE_SMALL_SPACING)
			.Add(fStopButton)
			.Add(fCurrentStar)
			.Add(fNowPlayingView)
			.Add(fFormatView)
			.Add(fLevelMeter)
			.AddGlue()
			.Add(fStatusView)
			.SetInsets(B_USE_WINDOW_INSETS, 0, B_USE_WINDOW_INSETS,
				B_USE_WINDOW_INSETS)
		.End();

	fStopButton->Hide(); // only shown while playing or reconnecting
	fCurrentStar->Hide(); // shown once a station has been picked

	AddShortcut('D', B_COMMAND_KEY, new BMessage(kMsgToggleFavorite));

	// A reconnect waiting out its backoff tries at once when the network
	// comes back (RadioPlayer::NetworkChanged).
	start_watching_network(B_WATCH_NETWORK_INTERFACE_CHANGES
		| B_WATCH_NETWORK_LINK_CHANGES | B_WATCH_NETWORK_WLAN_CHANGES,
		BMessenger(this));

	// Polls RadioPlayer::CurrentLevel() 10x/sec to drive the level meter -
	// simpler and cheaper than plumbing a message from the audio thread on
	// every single buffer callback.
	fLevelRunner = new BMessageRunner(BMessenger(this),
		new BMessage(kMsgLevelTick), 100000);

	StartLoad();
}

MainWindow::~MainWindow()
{
	delete fLevelRunner;
}

bool
MainWindow::QuitRequested()
{
	stop_watching_network(BMessenger(this));
	fPlayer.Stop();
	be_app->PostMessage(B_QUIT_REQUESTED);
	return true;
}

void
MainWindow::SetStatusText(const std::string& text)
{
	fStatusView->SetText(text.c_str());
}

void
MainWindow::StartLoad()
{
	SetStatusText("Loading stations...");
	LoadArgs* args = new LoadArgs(this);
	thread_id t = spawn_thread(&MainWindow::LoadThreadEntry, "station-load",
		B_NORMAL_PRIORITY, args);
	if (t < 0) {
		delete args;
		SetStatusText("Failed to start loader thread");
		return;
	}
	resume_thread(t);
}

status_t
MainWindow::LoadThreadEntry(void* cookie)
{
	LoadArgs* args = static_cast<LoadArgs*>(cookie);
	MainWindow* window = args->window;
	delete args;

	// JsonValue::Parse() throws std::runtime_error on malformed input - an
	// exception escaping a spawned thread's entry function is fatal (Haiku,
	// like any C++ program, calls std::terminate()/abort() for that), so a
	// single bad/truncated country file must not be allowed to crash the
	// whole app. Report it as a normal failed LoadResult instead.
	StationCache::LoadResult result;
	try {
		result = StationCache::Load();
	} catch (const std::exception& e) {
		result.ok = false;
		result.error = std::string("station data parse error: ") + e.what();
	} catch (...) {
		result.ok = false;
		result.error = "station data parse error: unknown exception";
	}

	BMessage msg(kMsgLoadDone);
	msg.AddPointer("result", new StationCache::LoadResult(result));
	BMessenger(window).SendMessage(&msg);
	return B_OK;
}

// Rebuilds the country list from fStationsByCountry, showing only entries
// matching fCountryFilterView's text (case-insensitive substring, live as
// the user types). Filtering only changes what's visible here - the
// authoritative selection (fSelectedCountryName) and the station panel are
// untouched even if the selected country's row is filtered out of view, the
// same as the other ports (see ui.rs) - only clicking a row changes it (see
// the kMsgCountrySelected handler in MessageReceived).
void
MainWindow::PopulateCountries()
{
	for (int32 i = fCountryListView->CountItems() - 1; i >= 0; i--)
		delete fCountryListView->RemoveItem(i);

	// pinned, whatever the filter says
	FavoritesItem* favorites = new FavoritesItem();
	favorites->SetCount(fFavorites.Keys().size());
	fCountryListView->AddItem(favorites);

	std::string needle = ToLower(fCountryFilterView->Text());
	int32 selectIndex = fShowingFavorites ? 0 : -1;

	for (std::map<std::string, std::vector<Station> >::const_iterator it
			= fStationsByCountry.begin(); it != fStationsByCountry.end(); ++it) {
		const std::string& name = it->first;
		if (!MatchesFilter(name, needle))
			continue;
		fCountryListView->AddItem(new BStringItem(name.c_str()));
		if (name == fSelectedCountryName)
			selectIndex = fCountryListView->CountItems() - 1;
	}

	if (selectIndex >= 0) {
		fCountryListView->Select(selectIndex);
	} else if (fSelectedCountryName.empty() && !fShowingFavorites) {
		// Nothing selected yet (first population after a successful load):
		// the favorites if there are any, else the first country.
		bool anyFavorite = false;
		for (size_t i = 0; i < fFavorites.Keys().size(); i++) {
			if (fStationsByKey.count(fFavorites.Keys()[i]) > 0)
				anyFavorite = true;
		}
		if (anyFavorite || fCountryListView->CountItems() < 2) {
			fShowingFavorites = true;
			fCountryListView->Select(0);
		} else {
			fCountryListView->Select(1);
			BStringItem* item
				= static_cast<BStringItem*>(fCountryListView->ItemAt(1));
			fSelectedCountryName = item->Text();
		}
		PopulateStationsForSelectedCountry();
	}
}

// Rebuilds the station list for fSelectedCountryName, showing only entries
// matching fStationFilterView's text (case-insensitive substring, live as
// the user types).
void
MainWindow::PopulateStationsForSelectedCountry()
{
	for (int32 i = fStationListView->CountItems() - 1; i >= 0; i--)
		delete fStationListView->RemoveItem(i);

	std::string needle = ToLower(fStationFilterView->Text());

	if (fShowingFavorites) {
		// in the order they were starred; keys this data set does not
		// have are skipped (and kept in the file)
		const std::vector<std::string>& keys = fFavorites.Keys();
		for (size_t i = 0; i < keys.size(); i++) {
			std::map<std::string, KeyedStation>::const_iterator found
				= fStationsByKey.find(keys[i]);
			if (found == fStationsByKey.end())
				continue;
			const Station& station = *found->second.station;
			if (!MatchesFilter(station.name, needle))
				continue;
			StationItem* item = new StationItem(station, true);
			item->SetSecondary(found->second.country);
			fStationListView->AddItem(item);
		}
		return;
	}

	std::map<std::string, std::vector<Station> >::const_iterator it
		= fStationsByCountry.find(fSelectedCountryName);
	if (it == fStationsByCountry.end())
		return;

	for (size_t i = 0; i < it->second.size(); i++) {
		const Station& station = it->second[i];
		if (MatchesFilter(station.name, needle)) {
			fStationListView->AddItem(new StationItem(station,
				fFavorites.Contains(station)));
		}
	}
}

// Favorites key -> station, for the Favorites list. The pointers are into
// fStationsByCountry, which is not changed after the load.
void
MainWindow::IndexStations()
{
	fStationsByKey.clear();
	for (std::map<std::string, std::vector<Station> >::const_iterator it
			= fStationsByCountry.begin(); it != fStationsByCountry.end(); ++it) {
		for (size_t i = 0; i < it->second.size(); i++) {
			std::string key = Favorites::KeyFor(it->second[i]);
			if (key.empty() || fStationsByKey.count(key) > 0)
				continue;
			KeyedStation entry;
			entry.station = &it->second[i];
			entry.country = it->first;
			fStationsByKey[key] = entry;
		}
	}
}

void
MainWindow::ToggleFavorite(const Station& station)
{
	if (Favorites::KeyFor(station).empty())
		return;
	fFavorites.Toggle(station);

	if (fShowingFavorites) {
		// an unstarred row leaves the list; keep the selection near it
		int32 selected = fStationListView->CurrentSelection();
		PopulateStationsForSelectedCountry();
		if (selected >= fStationListView->CountItems())
			selected = fStationListView->CountItems() - 1;
		if (selected >= 0)
			fStationListView->Select(selected);
	}
	UpdateFavoriteMarks();
}

// The stars in the lists and next to the now-playing text, and the
// Favorites row's count, after the favorites changed.
void
MainWindow::UpdateFavoriteMarks()
{
	for (int32 i = 0; i < fStationListView->CountItems(); i++) {
		StationItem* item
			= static_cast<StationItem*>(fStationListView->ItemAt(i));
		bool starred = fFavorites.Contains(item->station);
		if (item->IsStarred() != starred) {
			item->SetStarred(starred);
			fStationListView->InvalidateItem(i);
		}
	}
	FavoritesItem* favorites
		= dynamic_cast<FavoritesItem*>(fCountryListView->ItemAt(0));
	if (favorites != NULL) {
		favorites->SetCount(fFavorites.Keys().size());
		fCountryListView->InvalidateItem(0);
	}
	bool current = !fCurrentStation.url.empty()
		&& fFavorites.Contains(fCurrentStation);
	fCurrentStar->SetValue(current ? B_CONTROL_ON : B_CONTROL_OFF);
	fCurrentStar->SetToolTip(current ? "Remove from Favorites"
		: "Add to Favorites");
	if (fShowingFavorites && fStationListView->IsEmpty()
		&& ToLower(fStationFilterView->Text()).empty())
		SetStatusText("No favorites yet: click a station's star");
}

// "Connection lost, reconnecting in N s" counts down once a second.
void
MainWindow::UpdateReconnectCountdown()
{
	if (fRetryDeadline == 0)
		return;
	bigtime_t left = fRetryDeadline - system_time();
	int32 seconds = left <= 0 ? 0 : (int32)((left + 999999) / 1000000);
	if (seconds == fRetryShown)
		return;
	fRetryShown = seconds;
	char text[64];
	snprintf(text, sizeof(text), "Connection lost, reconnecting in %d s: ",
		(int)seconds);
	fNowPlayingView->SetText((text + fReconnectStation).c_str());
}

void
MainWindow::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgCountrySelected:
		{
			int32 index = fCountryListView->CurrentSelection();
			if (index < 0)
				break;
			BStringItem* item
				= static_cast<BStringItem*>(fCountryListView->ItemAt(index));
			if (item == NULL)
				break;
			if (dynamic_cast<FavoritesItem*>(item) != NULL) {
				if (!fShowingFavorites) {
					fShowingFavorites = true;
					fStationFilterView->SetText("");
					PopulateStationsForSelectedCountry();
					UpdateFavoriteMarks();
				}
				break;
			}
			std::string name = item->Text();
			if (name != fSelectedCountryName || fShowingFavorites) {
				fShowingFavorites = false;
				fSelectedCountryName = name;
				fStationFilterView->SetText("");
				PopulateStationsForSelectedCountry();
			}
			break;
		}

		case kMsgCountryFilterChanged:
			PopulateCountries();
			break;

		case kMsgStationFilterChanged:
			PopulateStationsForSelectedCountry();
			break;

		case kMsgStationInvoked:
		{
			int32 index = fStationListView->CurrentSelection();
			if (index < 0)
				break;
			StationItem* item
				= static_cast<StationItem*>(fStationListView->ItemAt(index));
			if (item == NULL)
				break;
			fCurrentStation = item->station;
			fPlayer.Play(item->station);
			if (fCurrentStar->IsHidden())
				fCurrentStar->Show();
			UpdateFavoriteMarks();
			break;
		}

		case kMsgToggleFavorite:
		{
			int32 index;
			if (message->FindInt32("index", &index) != B_OK)
				index = fStationListView->CurrentSelection();
			StationItem* item = index >= 0
				? static_cast<StationItem*>(fStationListView->ItemAt(index))
				: NULL;
			if (item != NULL) {
				Station station = item->station;
				ToggleFavorite(station);
			} else if (!fCurrentStation.url.empty())
				ToggleFavorite(fCurrentStation);
			break;
		}

		case kMsgToggleCurrentFavorite:
			if (!fCurrentStation.url.empty())
				ToggleFavorite(fCurrentStation);
			break;

		case B_NETWORK_MONITOR:
		{
			int32 opcode = 0;
			message->FindInt32("opcode", &opcode);
			// not the frequent scans, nor something going away
			if (opcode == B_NETWORK_INTERFACE_ADDED
				|| opcode == B_NETWORK_INTERFACE_CHANGED
				|| opcode == B_NETWORK_DEVICE_LINK_CHANGED
				|| opcode == B_NETWORK_WLAN_JOINED)
				fPlayer.NetworkChanged();
			break;
		}

		case kMsgStopPlayback:
			fPlayer.Stop();
			break;

		case kMsgLoadDone:
		{
			StationCache::LoadResult* result = NULL;
			if (message->FindPointer("result", reinterpret_cast<void**>(&result))
					== B_OK && result != NULL) {
				if (result->ok) {
					fStationsByCountry = result->byCountry;
					IndexStations();
					PopulateCountries();
					char countText[16];
					snprintf(countText, sizeof(countText), "%lu",
						static_cast<unsigned long>(fStationsByCountry.size()));
					std::string status = "Loaded "
						+ std::string(countText) + " countries";
					if (!result->error.empty())
						status += " (" + result->error + ")";
					SetStatusText(status);
				} else {
					SetStatusText("Failed to load stations: " + result->error);
				}
				delete result;
			}
			break;
		}

		case kMsgLevelTick:
			fLevelMeter->SetLevel(fPlayer.CurrentLevel());
			UpdateReconnectCountdown();
			break;

		case RadioPlayer::kStatusMessage:
			HandlePlayerStatus(message);
			break;

		default:
			BWindow::MessageReceived(message);
	}
}

void
MainWindow::HandlePlayerStatus(BMessage* message)
{
	int32 state = RadioPlayer::kStopped;
	message->FindInt32("state", &state);
	const char* stationName = "";
	message->FindString("station", &stationName);
	const char* detail = "";
	message->FindString("detail", &detail);

	bool reconnecting = false;
	message->FindBool("reconnecting", &reconnecting);
	fRetryDeadline = 0;
	fRetryShown = -1;

	switch (state) {
		case RadioPlayer::kConnecting:
			fFormatView->SetText("");
			if (reconnecting) {
				// the stop button stays: it also ends the retrying
				int32 retryIn = 0;
				message->FindInt32("retry_in", &retryIn);
				message->FindInt32("attempt", &fReconnectAttempt);
				fReconnectStation = stationName;
				if (retryIn > 0) {
					fRetryDeadline = system_time()
						+ (bigtime_t)retryIn * 1000000;
					UpdateReconnectCountdown();
				} else {
					char text[64];
					snprintf(text, sizeof(text),
						"Reconnecting (try %d): ",
						(int)fReconnectAttempt);
					fNowPlayingView->SetText(
						(text + std::string(stationName)).c_str());
				}
				if (fStopButton->IsHidden())
					fStopButton->Show();
				break;
			}
			fNowPlayingView->SetText(
				(std::string("Connecting: ") + stationName).c_str());
			if (!fStopButton->IsHidden())
				fStopButton->Hide();
			break;
		case RadioPlayer::kPlaying:
			fNowPlayingView->SetText("Now Playing");
			fFormatView->SetText(FormatCodecBitrate(fCurrentStation).c_str());
			if (fStopButton->IsHidden())
				fStopButton->Show();
			break;
		case RadioPlayer::kStopped:
			fNowPlayingView->SetText("Stopped");
			fFormatView->SetText("");
			if (!fStopButton->IsHidden())
				fStopButton->Hide();
			break;
		case RadioPlayer::kError:
			fNowPlayingView->SetText((std::string("Error (")
				+ stationName + "): " + detail).c_str());
			fFormatView->SetText("");
			if (!fStopButton->IsHidden())
				fStopButton->Hide();
			break;
	}
}
