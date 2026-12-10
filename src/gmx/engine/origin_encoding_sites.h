#pragma once

#include "gmx/patching/site.h"

#include <cstddef>

// engine.dll's numbers for origins sent as doubles (origin_encoding_patch.h). g_PropTypeFns is found by its rows'
// type names, not by a pattern. engine_srv.so (GCC) has the same columns and layouts: g_PropTypeFns in .data with the
// same 9 functions a row, its GetTypeNameString stubs `lea rax, name` then `ret`; Float_Decode, Generic_FastCopy and
// DecodeFloat read DecodeInfo, CRecvProxyData, SendProp and RecvProp at the offsets below

namespace gmx::engine::sites
{
	// g_PropTypeFns, one row per SendPropType: Encode, Decode, CompareDeltas, FastCopy, GetTypeNameString, IsZero,
	// DecodeZero, IsEncodedZero, SkipProp
	inline constexpr Value<std::size_t> PropTypeRowFunctions = Value<std::size_t>("g_PropTypeFns: functions in a row").With(Windows64, 9).With(LinuxDev64, 9);
	inline constexpr Value<std::size_t> PropTypeEncode = Value<std::size_t>("g_PropTypeFns: Encode").With(Windows64, 0).With(LinuxDev64, 0);
	inline constexpr Value<std::size_t> PropTypeDecode = Value<std::size_t>("g_PropTypeFns: Decode").With(Windows64, 1).With(LinuxDev64, 1);
	inline constexpr Value<std::size_t> PropTypeCompareDeltas = Value<std::size_t>("g_PropTypeFns: CompareDeltas").With(Windows64, 2).With(LinuxDev64, 2);
	/// The local network backdoor's copy, send proxy to receive proxy
	inline constexpr Value<std::size_t> PropTypeFastCopy = Value<std::size_t>("g_PropTypeFns: FastCopy").With(Windows64, 3).With(LinuxDev64, 3);
	inline constexpr Value<std::size_t> PropTypeTypeName = Value<std::size_t>("g_PropTypeFns: GetTypeNameString").With(Windows64, 4).With(LinuxDev64, 4);
	inline constexpr Value<std::size_t> PropTypeIsEncodedZero = Value<std::size_t>("g_PropTypeFns: IsEncodedZero").With(Windows64, 7).With(LinuxDev64, 7);
	inline constexpr Value<std::size_t> PropTypeSkipProp = Value<std::size_t>("g_PropTypeFns: SkipProp").With(Windows64, 8).With(LinuxDev64, 8);

	// SendProp: its name, its flags, its proxy
	inline constexpr Value<std::ptrdiff_t> SendPropName = Value<std::ptrdiff_t>("SendProp: m_pVarName").With(Windows64, 0x48).With(LinuxDev64, 0x48);
	inline constexpr Value<std::ptrdiff_t> SendPropFlags = Value<std::ptrdiff_t>("SendProp: m_Flags").With(Windows64, 0x54).With(LinuxDev64, 0x54);
	inline constexpr Value<std::ptrdiff_t> SendPropProxy = Value<std::ptrdiff_t>("SendProp: m_ProxyFn").With(Windows64, 0x58).With(LinuxDev64, 0x58);
	/// Where the prop's value is in the struct it's sent from
	inline constexpr Value<std::ptrdiff_t> SendPropOffset = Value<std::ptrdiff_t>("SendProp: m_Offset").With(Windows64, 0x70).With(LinuxDev64, 0x70);

	// DecodeInfo: CRecvProxyData (receive prop, value, element, object id), then struct, data, send prop, bits in
	inline constexpr Value<std::ptrdiff_t> DecodeRecvProp = Value<std::ptrdiff_t>("DecodeInfo: m_pRecvProp").With(Windows64, 0x0).With(LinuxDev64, 0x0);
	inline constexpr Value<std::ptrdiff_t> DecodeValue = Value<std::ptrdiff_t>("DecodeInfo: m_Value").With(Windows64, 0x8).With(LinuxDev64, 0x8);
	inline constexpr Value<std::ptrdiff_t> DecodeObjectId = Value<std::ptrdiff_t>("DecodeInfo: m_ObjectID").With(Windows64, 0x24).With(LinuxDev64, 0x24);
	inline constexpr Value<std::ptrdiff_t> DecodeStruct = Value<std::ptrdiff_t>("DecodeInfo: m_pStruct").With(Windows64, 0x28).With(LinuxDev64, 0x28);
	inline constexpr Value<std::ptrdiff_t> DecodeData = Value<std::ptrdiff_t>("DecodeInfo: m_pData").With(Windows64, 0x30).With(LinuxDev64, 0x30);
	inline constexpr Value<std::ptrdiff_t> DecodeSendProp = Value<std::ptrdiff_t>("DecodeInfo: m_pProp").With(Windows64, 0x38).With(LinuxDev64, 0x38);
	inline constexpr Value<std::ptrdiff_t> DecodeIn = Value<std::ptrdiff_t>("DecodeInfo: m_pIn").With(Windows64, 0x40).With(LinuxDev64, 0x40);

	// RecvProp: its proxy, where its value goes in the struct it's received into
	inline constexpr Value<std::ptrdiff_t> RecvPropProxy = Value<std::ptrdiff_t>("RecvProp: m_ProxyFn").With(Windows64, 0x30).With(LinuxDev64, 0x30);
	inline constexpr Value<std::ptrdiff_t> RecvPropOffset = Value<std::ptrdiff_t>("RecvProp: m_Offset").With(Windows64, 0x48).With(LinuxDev64, 0x48);

	/// CRecvProxyData, as FastCopy fills it: the DVariant's type after its 0x10 bytes of value (its size is
	/// origin_encoding_patch.cpp's RecvProxyDataSize: a buffer's)
	inline constexpr Value<std::ptrdiff_t> ProxyDataType = Value<std::ptrdiff_t>("CRecvProxyData: m_Value.m_Type").With(Windows64, 0x18).With(LinuxDev64, 0x18);
	inline constexpr Value<std::ptrdiff_t> ProxyDataElement = Value<std::ptrdiff_t>("CRecvProxyData: m_iElement").With(Windows64, 0x20).With(LinuxDev64, 0x20);
}
