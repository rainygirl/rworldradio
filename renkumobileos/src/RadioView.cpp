#include "RadioView.h"

#include <Directory.h>
#include <MessageRunner.h>
#include <FindDirectory.h>
#include <NetworkDevice.h>
#include <NetworkInterface.h>
#include <NetworkRoster.h>
#include <Path.h>
#include <Roster.h>
#include <Window.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "KeyboardView.h"
#include "RenkuMobileUI.h"

using namespace renku;

namespace {

const size_t kMaxRecent = 30;
const size_t kMaxStationResults = 200;

// e.g. "MP3 128kbps"; radio-browser writes "UNKNOWN" for an unknown codec.
std::string
FormatCodec(const Station& station)
{
	std::string text = station.codec == "UNKNOWN" ? "" : station.codec;
	if (station.bitrate > 0) {
		if (!text.empty())
			text += " ";
		char bitrate[16];
		snprintf(bitrate, sizeof(bitrate), "%dkbps", station.bitrate);
		text += bitrate;
	}
	return text;
}

BPath
SettingsPath(const char* name)
{
	BPath path;
	find_directory(B_USER_SETTINGS_DIRECTORY, &path);
	path.Append("RWorldRadio");
	create_directory(path.Path(), 0755);
	path.Append(name);
	return path;
}

std::vector<std::string>
ReadList(const char* name)
{
	std::vector<std::string> list;
	FILE* file = fopen(SettingsPath(name).Path(), "r");
	if (file == NULL)
		return list;
	char line[256];
	while (fgets(line, sizeof(line), file) != NULL) {
		line[strcspn(line, "\r\n")] = '\0';
		if (line[0] != '\0')
			list.push_back(line);
	}
	fclose(file);
	return list;
}

// ASCII lower case, for matching without regard to case
std::string
Folded(const std::string& text)
{
	std::string folded(text);
	for (size_t i = 0; i < folded.size(); i++) {
		if (folded[i] >= 'A' && folded[i] <= 'Z')
			folded[i] += 'a' - 'A';
	}
	return folded;
}

// the query's words, folded
std::vector<std::string>
QueryWords(const std::string& query)
{
	std::vector<std::string> words;
	std::string folded = Folded(query);
	size_t start = 0;
	while (start < folded.size()) {
		size_t end = folded.find(' ', start);
		if (end == std::string::npos)
			end = folded.size();
		if (end > start)
			words.push_back(folded.substr(start, end - start));
		start = end + 1;
	}
	return words;
}

// true if every word occurs in one of the texts
bool
Matches(const std::vector<std::string>& words, const std::string& first,
	const std::string& second = std::string())
{
	for (size_t i = 0; i < words.size(); i++) {
		if (first.find(words[i]) == std::string::npos
			&& second.find(words[i]) == std::string::npos)
			return false;
	}
	return true;
}

} // namespace


RadioView::RadioView(BRect frame, RadioPlayer* player)
	:
	BView(frame, "radio", B_FOLLOW_ALL, B_WILL_DRAW | B_FRAME_EVENTS),
	fPlayer(player),
	fScreen(kScreenRoot),
	fPivot(kPivotCountries),
	fScroll(0),
	fRootScroll(0),
	fCountryFromSearch(false),
	fSearchScroll(0),
	fKeyboard(NULL),
	fLoaded(false),
	fHasCurrent(false),
	fState(RadioPlayer::kStopped),
	fLevel(0),
	fWifiBars(0),
	fBluetooth(false),
	fTicks(0),
	fDownScroll(0),
	fTracking(false),
	fAxis(0),
	fPressedRow(-1),
	fSampleCount(0),
	fVelocity(0),
	fFlingRunner(NULL),
	fFlingTime(0)
{
	SetViewColor(B_TRANSPARENT_COLOR);
	_LoadLists();
	_UpdateStatusIcons();
}


//	#pragma mark - data


void
RadioView::SetStations(
	const std::map<std::string, std::vector<Station> >& byCountry)
{
	fByCountry = byCountry;
	fCountries.clear();
	fByUuid.clear();
	for (std::map<std::string, std::vector<Station> >::iterator it
			= fByCountry.begin(); it != fByCountry.end(); ++it) {
		fCountries.push_back(it->first);
		for (size_t i = 0; i < it->second.size(); i++) {
			// the bundled data set has no uuids: key favorites and recent
			// by the stream URL then
			Station& station = it->second[i];
			if (station.uuid.empty())
				station.uuid = station.url;
			if (!station.uuid.empty())
				fByUuid[station.uuid] = station;
		}
	}
	fLoaded = true;
	if (fScreen == kScreenSearch)
		_Search();
	Invalidate();
}


void
RadioView::SetLoadError(const std::string& error)
{
	fLoaded = true;
	fLoadError = error;
	Invalidate();
}


void
RadioView::SetPlayerState(int32 state, const std::string& detail)
{
	fState = state;
	fDetail = detail;
	if (state == RadioPlayer::kPlaying && fHasCurrent
		&& !fCurrent.uuid.empty()) {
		fRecent.erase(std::remove(fRecent.begin(), fRecent.end(),
			fCurrent.uuid), fRecent.end());
		fRecent.insert(fRecent.begin(), fCurrent.uuid);
		if (fRecent.size() > kMaxRecent)
			fRecent.resize(kMaxRecent);
		_SaveList("recent", fRecent);
	}
	Invalidate();
}


void
RadioView::Tick(float level)
{
	// ten times a second: the level meter; once a second the clock, every
	// five the Wi-Fi and Bluetooth icons
	fTicks++;
	if (fTicks % 50 == 0)
		_UpdateStatusIcons();
	if (fTicks % 10 == 0)
		Invalidate(BRect(0, 0, Bounds().right, StatusBarHeight()));
	if (fHasCurrent && (level != fLevel || fLevel != 0)) {
		fLevel = level;
		Invalidate(_NowPlayingFrame());
	}
}


void
RadioView::_UpdateStatusIcons()
{
	fWifiBars = 0;
	BNetworkRoster& roster = BNetworkRoster::Default();
	BNetworkInterface interface;
	uint32 cookie = 0;
	while (roster.GetNextInterface(&cookie, interface) == B_OK) {
		BNetworkDevice device(interface.Name());
		if (!device.IsWireless())
			continue;
		uint32 networkCookie = 0;
		wireless_network network;
		if (device.GetNextAssociatedNetwork(networkCookie, network) == B_OK) {
			int signal = network.signal_strength;
			fWifiBars = signal >= 40 ? 3 : signal >= 25 ? 2 : 1;
		} else if (device.HasLink())
			fWifiBars = 2;
		break;
	}
	fBluetooth = be_roster->IsRunning(
		"application/x-vnd.Haiku-bluetooth_server");
}


void
RadioView::_LoadLists()
{
	fFavorites = ReadList("favorites");
	fRecent = ReadList("recent");
}


void
RadioView::_SaveList(const char* name, const std::vector<std::string>& list)
{
	FILE* file = fopen(SettingsPath(name).Path(), "w");
	if (file == NULL)
		return;
	for (size_t i = 0; i < list.size(); i++)
		fprintf(file, "%s\n", list[i].c_str());
	fclose(file);
}


bool
RadioView::_IsFavorite(const std::string& uuid) const
{
	return std::find(fFavorites.begin(), fFavorites.end(), uuid)
		!= fFavorites.end();
}


//	#pragma mark - layout


float
RadioView::_ListTop() const
{
	if (fScreen == kScreenCountry)
		return HeaderHeight(true);
	if (fScreen == kScreenSearch)
		return HeaderHeight(false) + floorf(64 * Unit());
	return HeaderHeight(false) + floorf(52 * Unit());
}


float
RadioView::_ListBottom() const
{
	if (fKeyboard != NULL)
		return fKeyboard->Frame().top;
	if (fHasCurrent)
		return _NowPlayingFrame().top;
	return Bounds().bottom - SafeBottom();
}


float
RadioView::_RowHeight() const
{
	if (fScreen == kScreenRoot && fPivot == kPivotCountries)
		return RowHeight(false);
	return RowHeight(true);
}


int32
RadioView::_CountRows() const
{
	if (fScreen == kScreenCountry) {
		std::map<std::string, std::vector<Station> >::const_iterator it
			= fByCountry.find(fCountry);
		return it == fByCountry.end() ? 0 : it->second.size();
	}
	if (fScreen == kScreenSearch)
		return fResults.size();
	switch (fPivot) {
		case kPivotCountries:
			return fCountries.size();
		case kPivotFavorites:
			return fFavorites.size();
		default:
			return fRecent.size();
	}
}


const Station*
RadioView::_StationAt(int32 index) const
{
	if (fScreen == kScreenCountry) {
		std::map<std::string, std::vector<Station> >::const_iterator it
			= fByCountry.find(fCountry);
		if (it == fByCountry.end() || index < 0
			|| index >= (int32)it->second.size())
			return NULL;
		return &it->second[index];
	}
	if (fScreen == kScreenSearch) {
		if (index < 0 || index >= (int32)fResults.size())
			return NULL;
		return fResults[index].station;
	}
	const std::vector<std::string>& list
		= fPivot == kPivotFavorites ? fFavorites : fRecent;
	if (index < 0 || index >= (int32)list.size())
		return NULL;
	std::map<std::string, Station>::const_iterator it
		= fByUuid.find(list[index]);
	return it == fByUuid.end() ? NULL : &it->second;
}


float
RadioView::_MaxScroll() const
{
	float content = _CountRows() * _RowHeight() + 24 * Unit();
	return std::max(0.0f, content - (_ListBottom() - _ListTop()));
}


BRect
RadioView::_PivotLabel(int32 index)
{
	static const char* kLabels[] = { "Countries", "Favorites", "Recent" };
	float unit = Unit();
	float x = 16 * unit;
	float top = HeaderHeight(false);
	for (int32 i = 0; i < kPivotCount; i++) {
		renku::SetFont(this, 22, i == fPivot ? kWeightBold : kWeightLight);
		float width = StringWidth(kLabels[i]);
		BRect rect(x, top, x + width, top + floorf(52 * unit) - 1);
		if (i == index)
			return rect;
		x += width + 24 * unit;
	}
	return BRect();
}


BRect
RadioView::_SearchField() const
{
	float unit = Unit();
	float top = HeaderHeight(false) + 12 * unit;
	return BRect(16 * unit, top, Bounds().right - 16 * unit, top + 40 * unit);
}


BRect
RadioView::_NowPlayingFrame() const
{
	BRect bounds = Bounds();
	return BRect(0, bounds.bottom - SafeBottom() - floorf(84 * Unit()),
		bounds.right, bounds.bottom);
}


BRect
RadioView::_PlayButton() const
{
	float unit = Unit();
	BRect sheet = _NowPlayingFrame();
	float top = sheet.top + 22 * unit;
	return BRect(sheet.right - 16 * unit - 52 * unit, top,
		sheet.right - 16 * unit, top + 48 * unit);
}


BRect
RadioView::_StarButton() const
{
	float unit = Unit();
	BRect play = _PlayButton();
	return BRect(play.left - 12 * unit - 48 * unit, play.top,
		play.left - 12 * unit, play.bottom);
}


void
RadioView::FrameResized(float width, float height)
{
	fScroll = std::min(fScroll, _MaxScroll());
	Invalidate();
}


//	#pragma mark - drawing


void
RadioView::Draw(BRect updateRect)
{
	SetHighColor(kSurface);
	FillRect(updateRect);

	if (!fLoaded)
		_DrawEmpty("Loading stations...");
	else if (!fLoadError.empty() && fCountries.empty())
		_DrawEmpty(fLoadError.c_str());
	else if (_CountRows() == 0) {
		if (fScreen == kScreenSearch) {
			_DrawEmpty(fQuery.empty()
				? "Type a country or a station name."
				: "No country or station matches.");
		} else {
			_DrawEmpty(fPivot == kPivotFavorites
				? "Tap the star while a station plays to keep it here."
				: "Stations you play show up here.");
		}
	} else
		_DrawList(updateRect);

	Header header;
	header.wifiBars = fWifiBars;
	header.bluetooth = fBluetooth;
	header.playing = fHasCurrent && fState == RadioPlayer::kPlaying;
	header.back = true;
	header.tab = "RWorldRadio";
	if (fScreen == kScreenCountry) {
		header.tab = fCountryFromSearch ? "Search" : "Countries";
		header.title = fCountry.c_str();
	} else if (fScreen == kScreenRoot)
		header.actionIcon = kIconSearch;
	fSearchButton = BRect();
	DrawHeader(this, header,
		fScreen == kScreenRoot ? &fSearchButton : NULL);
	if (fScreen == kScreenRoot)
		_DrawPivot();
	else if (fScreen == kScreenSearch) {
		BRect band(0, HeaderHeight(false), Bounds().right, _ListTop() - 1);
		SetHighColor(kSurface);
		FillRect(band);
		DrawField(this, _SearchField(), fQuery.c_str(), "Country or station",
			fKeyboard != NULL);
		FillLine(this, band.bottom, 0, band.right);
	}

	if (fKeyboard != NULL) {
		// the keyboard covers the bottom
	} else if (fHasCurrent)
		_DrawNowPlaying();
	else
		DrawHomeIndicator(this);
}


void
RadioView::_DrawPivot()
{
	static const char* kLabels[] = { "Countries", "Favorites", "Recent" };
	float unit = Unit();
	float top = HeaderHeight(false);
	BRect band(0, top, Bounds().right, top + floorf(52 * unit) - 1);
	SetHighColor(kSurface);
	FillRect(band);
	for (int32 i = 0; i < kPivotCount; i++) {
		BRect label = _PivotLabel(i);
		renku::SetFont(this, 22, i == fPivot ? kWeightBold : kWeightLight);
		SetHighColor(i == fPivot ? kInk : kMuted);
		DrawText(this, kLabels[i], label);
		if (i == fPivot) {
			SetHighColor(kYellow);
			FillRect(BRect(label.left, band.bottom - 4 * unit + 1,
				label.right, band.bottom));
		}
	}
	FillLine(this, band.bottom, 0, band.right);
}


void
RadioView::_DrawEmpty(const char* text)
{
	float unit = Unit();
	float top = _ListTop() + 32 * unit;
	SetHighColor(kMuted);
	renku::SetFont(this, 17);
	DrawText(this, text, BRect(16 * unit, top, Bounds().right - 16 * unit,
		top + 32 * unit));
}


void
RadioView::_DrawList(BRect updateRect)
{
	float unit = Unit();
	float top = _ListTop();
	float bottom = _ListBottom();
	float height = _RowHeight();
	int32 count = _CountRows();
	BRect bounds = Bounds();

	int32 first = std::max(0, (int32)((fScroll - 16 * unit) / height));
	for (int32 i = first; i < count; i++) {
		float y = floorf(top + 16 * unit + i * height - fScroll);
		if (y > bottom)
			break;
		BRect frame(0, y, bounds.right, y + height - 1);
		if (!frame.Intersects(updateRect))
			continue;

		Row row;
		row.first = i == 0;
		row.pressed = i == fPressedRow;
		std::string subtitle;
		if (fScreen == kScreenSearch && fResults[i].station == NULL) {
			const std::string& country = fResults[i].country;
			char countText[32];
			snprintf(countText, sizeof(countText), "Country, %d stations",
				(int)fByCountry[country].size());
			subtitle = countText;
			row.title = country.c_str();
			row.subtitle = subtitle.c_str();
			row.icon = kIconGlobe;
			row.iconColor = kBlue;
			row.chevron = true;
			DrawRow(this, frame, row);
		} else if (fScreen == kScreenRoot && fPivot == kPivotCountries) {
			const std::string& country = fCountries[i];
			char countText[16];
			snprintf(countText, sizeof(countText), "%d",
				(int)fByCountry[country].size());
			row.title = country.c_str();
			row.value = countText;
			row.chevron = true;
			DrawRow(this, frame, row);
		} else {
			const Station* station = _StationAt(i);
			if (station == NULL) {
				row.title = "Station no longer listed";
				row.titleColor = kMuted;
				DrawRow(this, frame, row);
			} else {
				subtitle = FormatCodec(*station);
				if (fScreen != kScreenCountry) {
					subtitle = subtitle.empty() ? station->country
						: station->country + "  " + subtitle;
				}
				row.title = station->name.c_str();
				row.subtitle = subtitle.empty() ? NULL : subtitle.c_str();
				row.icon = kIconRadio;
				row.iconColor = _IsFavorite(station->uuid) ? kYellow : kNavy;
				row.selected = fHasCurrent && fCurrent.uuid == station->uuid
					&& !station->uuid.empty();
				DrawRow(this, frame, row);
			}
		}
		if (i == count - 1) {
			float hair = std::max(1.0f, floorf(unit / 2));
			FillLine(this, frame.bottom - hair + 1, 0, bounds.right);
		}
	}
}


void
RadioView::_DrawNowPlaying()
{
	float unit = Unit();
	BRect sheet = _NowPlayingFrame();
	DrawSheet(this, sheet, NULL);

	// the station's tile: be-yellow, the radio icon
	BRect tile(16 * unit, sheet.top + 22 * unit, 16 * unit + 48 * unit,
		sheet.top + 70 * unit);
	SetHighColor(kYellow);
	FillRect(tile);
	StrokeBevel(this, tile, false, make_color(255, 232, 140),
		make_color(178, 143, 0));
	SetHighColor(kOnYellow);
	DrawIcon(this, kIconRadio, BPoint(tile.left + tile.Width() / 2,
		tile.top + tile.Height() / 2), 26);

	BRect star = _StarButton();
	BRect play = _PlayButton();
	float left = tile.right + 12 * unit;
	float right = star.left - 8 * unit;

	SetHighColor(kInk);
	renku::SetFont(this, 17, kWeightBold);
	DrawText(this, fCurrent.name.c_str(), BRect(left, tile.top, right,
		tile.top + 24 * unit));

	std::string status;
	rgb_color color = kMuted;
	switch (fState) {
		case RadioPlayer::kConnecting:
			status = "Connecting...";
			break;
		case RadioPlayer::kPlaying:
		{
			status = "Playing";
			std::string codec = FormatCodec(fCurrent);
			if (!codec.empty())
				status += "  " + codec;
			break;
		}
		case RadioPlayer::kError:
			status = "Error: " + fDetail;
			color = kRedText;
			break;
		default:
			status = "Stopped";
			break;
	}
	SetHighColor(color);
	renku::SetFont(this, 13);
	DrawText(this, status.c_str(), BRect(left, tile.top + 24 * unit, right,
		tile.top + 40 * unit));

	// the level meter: a sunken bar filled in be-blue
	BRect meter(left, tile.bottom - 5 * unit, right, tile.bottom);
	SetHighColor(kSunken);
	FillRect(meter);
	if (fState == RadioPlayer::kPlaying && fLevel > 0) {
		SetHighColor(kBlue);
		FillRect(BRect(meter.left, meter.top,
			meter.left + meter.Width() * std::min(1.0f, fLevel), meter.bottom));
	}

	bool favorite = _IsFavorite(fCurrent.uuid);
	DrawButton(this, star, "");
	SetHighColor(favorite ? kStarOn : kInk);
	DrawIcon(this, favorite ? kIconStarFilled : kIconStar,
		BPoint(star.left + star.Width() / 2, star.top + star.Height() / 2), 22);

	bool active = fState == RadioPlayer::kPlaying
		|| fState == RadioPlayer::kConnecting;
	DrawButton(this, play, "", kButtonPrimary);
	SetHighColor(kWhite);
	DrawIcon(this, active ? kIconStop : kIconPlay,
		BPoint(play.left + play.Width() / 2, play.top + play.Height() / 2), 22);

	DrawHomeIndicator(this);
}


//	#pragma mark - touch


static const uint32 kMsgFling = 'rvFl';
static const bigtime_t kFlingFrame = 16000;
static const float kFlingDecay = 0.325f;	// s: the speed falls by e in it


RadioView::~RadioView()
{
	delete fFlingRunner;
}


void
RadioView::_Sample(float y)
{
	if (fSampleCount == kSamples) {
		memmove(fSamples, fSamples + 1, sizeof(fSamples[0]) * (kSamples - 1));
		fSampleCount--;
	}
	fSamples[fSampleCount].y = y;
	fSamples[fSampleCount].when = system_time();
	fSampleCount++;
}


bool
RadioView::_StopFling()
{
	if (fFlingRunner == NULL)
		return false;
	delete fFlingRunner;
	fFlingRunner = NULL;
	fVelocity = 0;
	return true;
}


/*!	One frame of a fling: the list goes on and slows down exponentially,
	as on iOS, stopping at its ends.
*/
void
RadioView::_Fling()
{
	if (fFlingRunner == NULL)
		return;
	bigtime_t now = system_time();
	float dt = (now - fFlingTime) / 1000000.0f;
	fFlingTime = now;
	float scroll = fScroll + fVelocity * dt;
	fVelocity *= expf(-dt / kFlingDecay);
	float maxScroll = _MaxScroll();
	if (scroll <= 0 || scroll >= maxScroll)
		fVelocity = 0;
	scroll = std::min(maxScroll, std::max(0.0f, scroll));
	if (scroll != fScroll) {
		fScroll = scroll;
		Invalidate(BRect(0, _ListTop(), Bounds().right, _ListBottom()));
	}
	if (fabsf(fVelocity) < 20 * Unit())
		_StopFling();
}


void
RadioView::MouseDown(BPoint where)
{
	SetMouseEventMask(B_POINTER_EVENTS, B_NO_POINTER_HISTORY);
	// a finger on a moving list stops it, and is not a tap
	bool wasFlinging = _StopFling();
	fDownPoint = where;
	fDownScroll = fScroll;
	fTracking = true;
	fAxis = wasFlinging ? 1 : 0;
	fSampleCount = 0;
	_Sample(where.y);

	// press feedback on list rows
	if (!wasFlinging && where.y >= _ListTop() && where.y < _ListBottom()) {
		float y = where.y - _ListTop() - 16 * Unit() + fScroll;
		int32 index = y >= 0 ? (int32)(y / _RowHeight()) : -1;
		if (index >= 0 && index < _CountRows()) {
			fPressedRow = index;
			Invalidate();
		}
	}
}


void
RadioView::MouseMoved(BPoint where, uint32 transit, const BMessage* drag)
{
	if (!fTracking)
		return;
	float unit = Unit();
	float dx = where.x - fDownPoint.x;
	float dy = where.y - fDownPoint.y;
	_Sample(where.y);
	if (fAxis == 0) {
		if (fabsf(dy) > 8 * unit && fabsf(dy) >= fabsf(dx))
			fAxis = 1;
		else if (fabsf(dx) > 8 * unit)
			fAxis = 2;
		if (fAxis != 0 && fPressedRow >= 0) {
			fPressedRow = -1;
			Invalidate();
		}
	}
	if (fAxis != 1)
		return;
	float scroll = std::min(_MaxScroll(), std::max(0.0f, fDownScroll - dy));
	if (scroll != fScroll) {
		fScroll = scroll;
		Invalidate(BRect(0, _ListTop(), Bounds().right, _ListBottom()));
	}
}


void
RadioView::MouseUp(BPoint where)
{
	if (!fTracking)
		return;
	fTracking = false;
	if (fAxis == 1) {
		// how fast the finger went over its last 100 ms: the list goes on
		_Sample(where.y);
		bigtime_t now = system_time();
		int32 first = fSampleCount - 1;
		while (first > 0 && now - fSamples[first - 1].when < 100000)
			first--;
		float dt = (fSamples[fSampleCount - 1].when - fSamples[first].when)
			/ 1000000.0f;
		if (dt > 0.01f && now - fSamples[fSampleCount - 1].when < 60000) {
			fVelocity = -(fSamples[fSampleCount - 1].y - fSamples[first].y)
				/ dt;
			if (fabsf(fVelocity) > 300 * Unit()) {
				fFlingTime = now;
				BMessage fling(kMsgFling);
				fFlingRunner = new BMessageRunner(BMessenger(this), &fling,
					kFlingFrame);
			}
		}
	}
	if (fPressedRow >= 0) {
		fPressedRow = -1;
		Invalidate();
	}

	float unit = Unit();
	float dx = where.x - fDownPoint.x;
	if (fAxis == 2) {
		// horizontal swipes: back (from the left), or the next pivot
		if (dx > 80 * unit) {
			if (fScreen != kScreenRoot)
				_Back();
			else if (fPivot > 0)
				_SetPivot(fPivot - 1);
		} else if (dx < -80 * unit && fScreen == kScreenRoot
			&& fPivot < kPivotCount - 1)
			_SetPivot(fPivot + 1);
		return;
	}
	if (fAxis == 0)
		_Tapped(where);
}


void
RadioView::_Tapped(BPoint where)
{
	float unit = Unit();

	// the yellow tab (in its row, or beside the notch): back, or home
	// from the top screen
	float tabTop = StatusBarHeight();
	if (where.y < tabTop + 50 * unit && where.x < 260 * unit) {
		if (fScreen != kScreenRoot)
			_Back();
		else
			Window()->Minimize(true);
		return;
	}

	if (fScreen == kScreenRoot && fSearchButton.Contains(where)) {
		_OpenSearch();
		return;
	}

	if (fScreen == kScreenSearch && where.y >= HeaderHeight(false)
		&& where.y < _ListTop()) {
		_ShowKeyboard(true);
		return;
	}

	if (fKeyboard == NULL && fHasCurrent
		&& where.y >= _NowPlayingFrame().top) {
		if (_StarButton().InsetByCopy(-6 * unit, -6 * unit).Contains(where))
			_ToggleFavorite();
		else if (_PlayButton().InsetByCopy(-6 * unit, -6 * unit)
				.Contains(where)) {
			if (fState == RadioPlayer::kPlaying
				|| fState == RadioPlayer::kConnecting)
				fPlayer->Stop();
			else
				_Play(fCurrent);
		}
		return;
	}

	if (fScreen == kScreenRoot && where.y >= HeaderHeight(false)
		&& where.y < _ListTop()) {
		for (int32 i = 0; i < kPivotCount; i++) {
			if (_PivotLabel(i).InsetByCopy(-12 * unit, 0).Contains(where)) {
				_SetPivot(i);
				return;
			}
		}
		return;
	}

	if (where.y < _ListTop() || where.y >= _ListBottom())
		return;
	float y = where.y - _ListTop() - 16 * unit + fScroll;
	if (y < 0)
		return;
	int32 index = (int32)(y / _RowHeight());
	if (index >= _CountRows())
		return;

	if (fScreen == kScreenRoot && fPivot == kPivotCountries) {
		_OpenCountry(fCountries[index], false);
		return;
	}
	if (fScreen == kScreenSearch && fResults[index].station == NULL) {
		_OpenCountry(fResults[index].country, true);
		return;
	}
	const Station* station = _StationAt(index);
	if (station != NULL) {
		// the now-playing sheet comes back in the keyboard's place
		_ShowKeyboard(false);
		_Play(*station);
	}
}


void
RadioView::_Back()
{
	if (fScreen == kScreenCountry && fCountryFromSearch) {
		fScreen = kScreenSearch;
		fScroll = std::min(fSearchScroll, _MaxScroll());
	} else if (fScreen != kScreenRoot) {
		_ShowKeyboard(false);
		fScreen = kScreenRoot;
		fScroll = std::min(fRootScroll, _MaxScroll());
	}
	fCountryFromSearch = false;
	Invalidate();
}


void
RadioView::_OpenCountry(const std::string& country, bool fromSearch)
{
	_ShowKeyboard(false);
	if (fromSearch)
		fSearchScroll = fScroll;
	else
		fRootScroll = fScroll;
	fCountryFromSearch = fromSearch;
	fCountry = country;
	fScroll = 0;
	fScreen = kScreenCountry;
	Invalidate();
}


void
RadioView::_OpenSearch()
{
	if (fPivot == kPivotCountries)
		fRootScroll = fScroll;
	fScreen = kScreenSearch;
	fScroll = 0;
	_Search();
	_ShowKeyboard(true);
	Invalidate();
}


/*!	Countries whose name has every word of the query, then stations whose
	name or country has them all (at most kMaxStationResults).
*/
void
RadioView::_Search()
{
	fResults.clear();
	std::vector<std::string> words = QueryWords(fQuery);
	if (words.empty())
		return;
	for (size_t i = 0; i < fCountries.size(); i++) {
		if (Matches(words, Folded(fCountries[i]))) {
			SearchResult result;
			result.country = fCountries[i];
			result.station = NULL;
			fResults.push_back(result);
		}
	}
	size_t stations = 0;
	for (std::map<std::string, std::vector<Station> >::const_iterator it
			= fByCountry.begin(); it != fByCountry.end()
				&& stations < kMaxStationResults; ++it) {
		std::string country = Folded(it->first);
		for (size_t i = 0; i < it->second.size()
				&& stations < kMaxStationResults; i++) {
			const Station& station = it->second[i];
			if (!Matches(words, Folded(station.name), country))
				continue;
			SearchResult result;
			result.country = it->first;
			result.station = &station;
			fResults.push_back(result);
			stations++;
		}
	}
}


void
RadioView::_ShowKeyboard(bool show)
{
	if (show && fKeyboard == NULL) {
		BRect frame = Bounds();
		frame.top = frame.bottom - KeyboardView::PreferredHeight() + 1;
		fKeyboard = new KeyboardView(frame, this);
		AddChild(fKeyboard);
		MakeFocus(true);
	} else if (!show && fKeyboard != NULL) {
		fKeyboard->RemoveSelf();
		delete fKeyboard;
		fKeyboard = NULL;
	} else
		return;
	fScroll = std::min(fScroll, _MaxScroll());
	Invalidate();
}


void
RadioView::MessageReceived(BMessage* message)
{
	if (message->what == kMsgFling) {
		_Fling();
		return;
	}
	if (message->what != kMsgKey) {
		BView::MessageReceived(message);
		return;
	}
	const char* key;
	if (message->FindString("key", &key) == B_OK)
		fQuery += key;
	switch (message->GetInt32("special", 0)) {
		case kKeyBackspace:
		{
			// drop the last UTF-8 character
			size_t length = fQuery.size();
			while (length > 0 && (fQuery[length - 1] & 0xc0) == 0x80)
				length--;
			if (length > 0)
				length--;
			fQuery.resize(length);
			break;
		}
		case kKeyEnter:
			_ShowKeyboard(false);
			return;
	}
	fScroll = 0;
	_Search();
	Invalidate();
}


void
RadioView::KeyDown(const char* bytes, int32 numBytes)
{
	if (fScreen != kScreenSearch) {
		if (bytes[0] == B_ESCAPE || bytes[0] == B_BACKSPACE)
			_Back();
		else
			BView::KeyDown(bytes, numBytes);
		return;
	}
	if (bytes[0] == B_ESCAPE) {
		_Back();
		return;
	}
	BMessage message(kMsgKey);
	if (bytes[0] == B_BACKSPACE)
		message.AddInt32("special", kKeyBackspace);
	else if (bytes[0] == B_ENTER)
		message.AddInt32("special", kKeyEnter);
	else if ((uint8)bytes[0] >= 0x20)
		message.AddString("key", BString(bytes, numBytes).String());
	else
		return;
	MessageReceived(&message);
}


void
RadioView::_SetPivot(int32 pivot)
{
	if (pivot == fPivot)
		return;
	if (fPivot == kPivotCountries)
		fRootScroll = fScroll;
	fPivot = pivot;
	fScroll = pivot == kPivotCountries ? fRootScroll : 0;
	fScroll = std::min(fScroll, _MaxScroll());
	Invalidate();
}


void
RadioView::_Play(const Station& station)
{
	bool hadSheet = fHasCurrent;
	fCurrent = station;
	fHasCurrent = true;
	fState = RadioPlayer::kConnecting;
	fDetail = "";
	fLevel = 0;
	fPlayer->Play(station);
	if (!hadSheet)
		fScroll = std::min(fScroll, _MaxScroll());
	Invalidate();
}


void
RadioView::_ToggleFavorite()
{
	if (fCurrent.uuid.empty())
		return;
	if (_IsFavorite(fCurrent.uuid)) {
		fFavorites.erase(std::remove(fFavorites.begin(), fFavorites.end(),
			fCurrent.uuid), fFavorites.end());
	} else
		fFavorites.push_back(fCurrent.uuid);
	_SaveList("favorites", fFavorites);
	Invalidate();
}
