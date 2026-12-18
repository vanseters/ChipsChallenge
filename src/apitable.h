#pragma once
namespace w16 {
struct ApiSig { const char* module; int ordinal; const char* name; int argBytes; };
extern const ApiSig g_apiSigs[];
extern const int g_apiSigCount;
}
