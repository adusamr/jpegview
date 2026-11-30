#pragma once

#include <unordered_map>

// Hash of the string an LPCTSTR points to, for std::unordered_map (formerly the hash and compare traits of
// stdext::hash_map, which the MSVC STL of Visual Studio 2026 no longer has)
class CHashCompareLPCTSTR
{
public:
	CHashCompareLPCTSTR() {}
	size_t operator( )(const LPCTSTR& Key) const;
};

// Equality of the strings two LPCTSTR point to (case sensitive), for std::unordered_map
class CEqualLPCTSTR
{
public:
	bool operator( )(const LPCTSTR& _Key1, const LPCTSTR& _Key2) const;
};

// Map with strings as keys (the strings must live as long as the map)
template<class TValue> using LPCTSTRHashMap = std::unordered_map<LPCTSTR, TValue, CHashCompareLPCTSTR, CEqualLPCTSTR>;