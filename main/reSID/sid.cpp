// Arduino SID wrapper — individual reSID/reSID/.cc translation units
// are compiled directly via main/CMakeLists.txt unless RESID_UNITY_BUILD is set.
#ifdef RESID_UNITY_BUILD
#include "reSID/envelope.cc"
#include "reSID/extfilt.cc"
#include "reSID/filter.cc"
#include "reSID/pot.cc"
#include "reSID/version.cc"
#include "reSID/voice.cc"
#include "reSID/wave6581__ST.cc"
#include "reSID/wave6581_P_T.cc"
#include "reSID/wave6581_PS_.cc"
#include "reSID/wave6581_PST.cc"
#include "reSID/wave.cc"
#include "reSID/sid.cc"
#endif
