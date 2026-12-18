#ifndef HAIKU_RADIO_MAIN_WINDOW_H
#define HAIKU_RADIO_MAIN_WINDOW_H

#include <Window.h>

#include <map>
#include <string>
#include <vector>

#include "Favorites.h"
#include "RadioPlayer.h"
#include "Station.h"

class BButton;
class BListView;
class BMessageRunner;
class BStringView;
class BTextControl;
class LevelMeterView;
class StarControl;

class MainWindow : public BWindow {
public:
	MainWindow();
	~MainWindow();

	void MessageReceived(BMessage* message);
	bool QuitRequested();

private:
	static const uint32 kMsgCountrySelected = 'ctSl';
	static const uint32 kMsgStationInvoked = 'stIv';
	static const uint32 kMsgLoadDone = 'ldDn';
	static const uint32 kMsgLevelTick = 'lvlT';
	static const uint32 kMsgStopPlayback = 'stpP';
	static const uint32 kMsgCountryFilterChanged = 'ctFl';
	static const uint32 kMsgStationFilterChanged = 'stFl';
	// "index": a row of the station list (its star was clicked); without
	// it, the selected row, or else the station playing (Command-D)
	static const uint32 kMsgToggleFavorite = 'fvTg';
	// the star next to the now-playing text
	static const uint32 kMsgToggleCurrentFavorite = 'fvCu';

	void StartLoad();
	static status_t LoadThreadEntry(void* cookie);
	void PopulateCountries();
	void PopulateStationsForSelectedCountry();
	void SetStatusText(const std::string& text);
	void IndexStations();
	void ToggleFavorite(const Station& station);
	void UpdateFavoriteMarks();
	void UpdateReconnectCountdown();
	void HandlePlayerStatus(BMessage* message);

	BListView* fCountryListView;
	BListView* fStationListView;
	BTextControl* fCountryFilterView;
	BTextControl* fStationFilterView;
	BStringView* fStatusView;
	BButton* fStopButton;
	BStringView* fNowPlayingView;
	BStringView* fFormatView;
	LevelMeterView* fLevelMeter;
	StarControl* fCurrentStar;
	BMessageRunner* fLevelRunner;

	// The station the user last invoked, kept only so the format/bitrate
	// label can be filled in from our own dataset once RadioPlayer confirms
	// kPlaying - the stream's actual negotiated media_format doesn't expose
	// a friendly codec name/bitrate the way the dataset record already does.
	Station fCurrentStation;

	// Authoritative selection, independent of which rows the country filter
	// currently shows/hides - mirrors the other ports (see ui.rs), where
	// filtering the country list narrows what's visible without touching
	// which country is actually selected, even if its row is filtered out.
	std::string fSelectedCountryName;

	// The Favorites row, pinned at the top of the country list, is selected
	// instead of a country: the station list shows the starred stations of
	// every country.
	bool fShowingFavorites;
	Favorites fFavorites;
	// Favorites key -> the station and its country, for the Favorites list
	struct KeyedStation {
		const Station* station;
		std::string country;
	};
	std::map<std::string, KeyedStation> fStationsByKey;

	// While a lost station waits for its next reconnect: when that is, for
	// the countdown in the now-playing text.
	bigtime_t fRetryDeadline;
	int32 fRetryShown;
	int32 fReconnectAttempt;
	std::string fReconnectStation;

	std::map<std::string, std::vector<Station> > fStationsByCountry;
	RadioPlayer fPlayer;
};

#endif
