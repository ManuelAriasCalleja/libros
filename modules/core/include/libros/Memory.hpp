// La memoria que el programa ha liberado pero el sistema no ha recuperado todavía (NF-6).
#pragma once

namespace libros {

// Devuelve al sistema la memoria libre. La biblioteca de C de Linux se la queda, a trozos, entre la que
// sigue en uso: tras escanear una colección grande, varias veces lo que se usa de verdad. Cuesta unas
// decenas de milisegundos. En los demás sistemas no hace nada.
void releaseFreeMemory();

} // namespace libros
