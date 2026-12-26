#pragma once
// GCC 16 implements the final C++26 saturation spelling. Qt 6.9 checks
// the feature macro but expects the earlier draft. Use Qt's own implementation.
#if __has_include( <QtCore/qglobal.h>)
#include <QtCore/qglobal.h>
#endif
#include <numeric>
#include <version>
#if defined( __cpp_lib_saturation_arithmetic ) && __cpp_lib_saturation_arithmetic >= 202603L                           \
    && __has_include( <QtCore/q26numeric.h>)
#pragma push_macro( "__cpp_lib_saturation_arithmetic" )
#undef __cpp_lib_saturation_arithmetic
#include <QtCore/q26numeric.h>
#pragma pop_macro( "__cpp_lib_saturation_arithmetic" )
#endif
