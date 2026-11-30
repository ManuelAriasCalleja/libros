#include "libros/Errors.hpp"

namespace libros {

Error::Error(const QString &message, const QString &details)
    : std::runtime_error(message.toStdString())
    , message_(message)
    , details_(details)
{
}

} // namespace libros
