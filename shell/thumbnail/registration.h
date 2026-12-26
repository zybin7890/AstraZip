#pragma once
#include "integration.h"

#include <map>
#include <string>
#include <utility>

namespace registration
{
using Text                      = std::wstring;
using Values                    = std::map<Text, Text>;
inline constexpr auto thumbnail = L"{E357FCCD-A995-4576-B01F-234630154E96}";
enum Result
{
    ok,
    conflict,
    failed
};

template <class Store>
AstraThumbnail::State inspect ( Store& store, const Text& ext, const Text& id, const Text& dll )
{
    using AstraThumbnail::State;
    const Text cls  = L"CLSID\\" + id;
    const Text link = ext + L"\\ShellEx\\" + thumbnail;
    if ( store.matches ( cls, { { L"AstraZipThumbnail", dll } } )
         && store.matches ( cls + L"\\InprocServer32", { { L"", dll }, { L"ThreadingModel", L"Apartment" } } )
         && store.matches ( link, { { L"", id } } ) )
        return State::Owned;
    return store.occupied ( ext, link, cls ) ? State::Conflict : State::Off;
}

// The registry adapter creates only previously absent keys. Each association
// has its own CLSID so removal does not touch the other extension.
template <class Store>
Result change ( Store& store, bool enable, const Text& ext, const Text& id, const Text& dll )
{
    const Text   cls    = L"CLSID\\" + id;
    const Text   server = cls + L"\\InprocServer32";
    const Text   link   = ext + L"\\ShellEx\\" + thumbnail;
    const Values owner{ { L"AstraZipThumbnail", dll } };
    const Values implementation{ { L"", dll }, { L"ThreadingModel", L"Apartment" } };
    const Values handler{ { L"", id } };
    if ( !enable )
    {
        if ( !store.userExists ( cls ) )
            return store.matches ( link, handler ) ? conflict : ok;
        if ( !store.matches ( cls, owner )
             || ( store.userExists ( server ) && !store.matches ( server, implementation ) ) )
            return conflict;
        if ( store.matches ( link, handler ) && !store.remove ( link, handler ) )
            return failed;
        if ( store.userExists ( server ) && !store.remove ( server, implementation ) )
            return failed;
        return store.remove ( cls, owner ) ? ok : failed;
    }
    const auto current = inspect ( store, ext, id, dll );
    if ( current == AstraThumbnail::State::Owned )
        return ok;
    if ( current != AstraThumbnail::State::Off )
        return conflict;
    if ( !store.create ( cls, owner ) )
        return failed;
    if ( !store.create ( server, implementation ) )
    {
        store.remove ( cls, owner );
        return failed;
    }
    if ( !store.create ( link, handler ) )
    {
        store.remove ( server, implementation );
        store.remove ( cls, owner );
        return failed;
    }
    return ok;
}
} // namespace registration
