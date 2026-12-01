#include "libros/Memory.hpp"

#include <cstdlib> // define __GLIBC__

#ifdef __GLIBC__
#include <malloc.h>
#endif

namespace libros {

void releaseFreeMemory()
{
#ifdef __GLIBC__
    malloc_trim(0);
#endif
}

} // namespace libros
