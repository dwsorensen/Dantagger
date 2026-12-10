#pragma once

// The Dantagger library's version.  The macros are the headers a program was
// compiled with; dt::version() is the library it runs with.  The shared
// library's soname carries MAJOR.MINOR (libdantagger.so.0.1): C++ has no
// stable binary interface, so a program built against another minor version
// does not load it (rebuild the program).  build.py reads these three lines.

#define DANTAGGER_VERSION_MAJOR 0
#define DANTAGGER_VERSION_MINOR 2
#define DANTAGGER_VERSION_PATCH 1

#define DANTAGGER_VERSION_STR_(x) #x
#define DANTAGGER_VERSION_STR(x) DANTAGGER_VERSION_STR_(x)
#define DANTAGGER_VERSION                                                                  \
    DANTAGGER_VERSION_STR(DANTAGGER_VERSION_MAJOR)                                         \
    "." DANTAGGER_VERSION_STR(DANTAGGER_VERSION_MINOR) "." DANTAGGER_VERSION_STR(DANTAGGER_VERSION_PATCH)

namespace dt {

// "MAJOR.MINOR.PATCH" of the library loaded at run time.
const char* version();

}  // namespace dt
