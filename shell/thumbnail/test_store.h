#pragma once
#include "registration.h"

#include <iostream>
using namespace registration;

struct Memory
{
    std::map<Text, Values> keys;
    bool                   inherited{};
    Text                   blocked;
    bool                   userExists ( const Text& path ) const
    {
        return keys.contains ( path );
    }
    bool occupied ( const Text&, const Text& link, const Text& cls ) const
    {
        return inherited || userExists ( link ) || userExists ( cls );
    }
    bool matches ( const Text& path, const Values& values ) const
    {
        if ( !userExists ( path ) )
            return false;
        auto& set = keys.at ( path );
        for ( auto& [ key, value ] : values )
            if ( !set.contains ( key ) || set.at ( key ) != value )
                return false;
        return true;
    }
    bool create ( const Text& path, const Values& values )
    {
        return path != blocked && keys.emplace ( path, values ).second;
    }
    bool remove ( const Text& path, const Values& values )
    {
        if ( !userExists ( path ) || keys.at ( path ) != values )
            return false;
        keys.erase ( path );
        return true;
    }
};
