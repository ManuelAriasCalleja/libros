#include "WindowsHandlers.hpp"

#include <QDir>
#include <QFileInfo>
#include <QProcess>

#include <array>
#include <string>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <objbase.h>
#include <shlguid.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>

namespace libros {

namespace {

// Qt ya prepara COM en el hilo de la ventana; las pruebas, sin ventana, no.
class ComScope {
public:
    ComScope()
        : started_(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)))
    {
    }
    ~ComScope()
    {
        if (started_)
            CoUninitialize();
    }
    ComScope(const ComScope &) = delete;
    ComScope &operator=(const ComScope &) = delete;

private:
    bool started_;
};

template<typename T>
class ComPointer {
public:
    ComPointer() = default;
    ~ComPointer()
    {
        if (pointer_)
            pointer_->Release();
    }
    ComPointer(const ComPointer &) = delete;
    ComPointer &operator=(const ComPointer &) = delete;
    T **out() { return &pointer_; }
    T *get() const { return pointer_; }
    T *operator->() const { return pointer_; }
    explicit operator bool() const { return pointer_ != nullptr; }

private:
    T *pointer_ = nullptr;
};

std::wstring extensionFor(const QString &format) { return (QLatin1Char('.') + format).toStdWString(); }

QString takeString(LPWSTR text)
{
    const QString out = text ? QString::fromWCharArray(text) : QString();
    CoTaskMemFree(text);
    return out;
}

QString handlerId(IAssocHandler *handler)
{
    LPWSTR text = nullptr;
    return SUCCEEDED(handler->GetName(&text)) ? takeString(text) : QString();
}

// El que abre hoy ese tipo de fichero: en Windows lo ha puesto el usuario, o un programa con su permiso.
QString defaultProgram(const std::wstring &extension)
{
    std::array<wchar_t, 2048> buffer {};
    DWORD size = DWORD(buffer.size());
    if (FAILED(AssocQueryStringW(
            ASSOCF_INIT_IGNOREUNKNOWN, ASSOCSTR_EXECUTABLE, extension.c_str(), L"open", buffer.data(), &size)))
        return {};
    return QString::fromWCharArray(buffer.data());
}

// Recorre los programas hasta que `visit` diga que ya está.
template<typename Visit>
void forEachHandler(const std::wstring &extension, Visit visit)
{
    ComPointer<IEnumAssocHandlers> list;
    if (FAILED(SHAssocEnumHandlers(extension.c_str(), ASSOC_FILTER_RECOMMENDED, list.out())) || !list)
        return;
    for (;;) {
        ComPointer<IAssocHandler> handler;
        ULONG fetched = 0;
        if (list->Next(1, handler.out(), &fetched) != S_OK || fetched != 1 || visit(handler.get()))
            return;
    }
}

} // namespace

QList<Viewer> windowsViewers(const QString &format)
{
    const ComScope com;
    const std::wstring extension = extensionFor(format);
    const QString usual = defaultProgram(extension);
    QList<Viewer> result;
    forEachHandler(extension, [&](IAssocHandler *handler) {
        Viewer viewer;
        viewer.id = handlerId(handler);
        LPWSTR name = nullptr;
        if (SUCCEEDED(handler->GetUIName(&name)))
            viewer.name = takeString(name);
        viewer.program = programName(viewer.id);
        if (viewer.id.compare(usual, Qt::CaseInsensitive) == 0)
            viewer.systemDefault = Viewer::Default::User;
        if (!viewer.id.isEmpty())
            result.append(viewer);
        return false;
    });
    return result;
}

bool openWithWindowsViewer(const Viewer &viewer, const QString &format, const QString &path)
{
    const QString native = QDir::toNativeSeparators(path);
    const QString option = readOnlyOption(viewer.program);
    if (!option.isEmpty() && QFileInfo(viewer.id).isFile()
        && QProcess::startDetached(viewer.id, { option, native }, QDir::homePath()))
        return true;

    const ComScope com;
    ComPointer<IShellItem> item;
    ComPointer<IDataObject> data;
    if (FAILED(SHCreateItemFromParsingName(native.toStdWString().c_str(), nullptr, IID_PPV_ARGS(item.out())))
        || FAILED(item->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(data.out()))))
        return false;
    bool opened = false;
    forEachHandler(extensionFor(format), [&](IAssocHandler *handler) {
        if (handlerId(handler) != viewer.id)
            return false;
        opened = SUCCEEDED(handler->Invoke(data.get()));
        return true;
    });
    return opened;
}

} // namespace libros
