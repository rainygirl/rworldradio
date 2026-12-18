#ifndef HAIKU_RADIO_FAVORITES_H
#define HAIKU_RADIO_FAVORITES_H

#include <string>
#include <vector>

#include "Station.h"

// The starred stations, kept in ~/config/settings/RWorldRadio/favorites:
// one key per line, in the order they were starred - the same file, and
// the same keys, as the RenkuMobileOS edition (renkumobileos/), so both
// share one list. A key is the station's uuid or, as the bundled data set
// has none, its stream URL.
//
// Keys of stations the current data set no longer has stay in the file,
// so a station that comes back in a later data set is starred again.
class Favorites {
public:
	Favorites();

	static std::string KeyFor(const Station& station);

	// Reads the file; a missing one is an empty list.
	void Load();

	bool Contains(const Station& station) const;
	// Stars or unstars the station and writes the file. Returns whether it
	// is starred now.
	bool Toggle(const Station& station);

	const std::vector<std::string>& Keys() const { return fKeys; }

private:
	bool Save() const;

	std::vector<std::string> fKeys;
};

#endif
