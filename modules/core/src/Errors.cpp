#include "libros/Errors.hpp"

namespace libros {

Error::Error(const QString &message, const QString &details, Kind kind)
    : std::runtime_error(message.toStdString())
    , message_(message)
    , details_(details)
    , kind_(kind)
{
}

} // namespace libros
