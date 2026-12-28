# Libros

A desktop catalog for e-book collections: it finds any book instantly, wherever it is,
and **never modifies your book files**, or removes any unless you ask it to. For Windows and Linux, in English,
Spanish, German, French, Italian and Portuguese.

[![Latest release](https://img.shields.io/github/v/release/ManuelAriasCalleja/libros)](https://github.com/ManuelAriasCalleja/libros/releases/latest)
![License](https://img.shields.io/badge/license-GPL--3.0--only-blue)
![Platforms](https://img.shields.io/badge/platforms-Windows%20%7C%20Linux-green)

![The main window: book covers in the middle, collections and filters on the left, and the details of the selected book on the right](docs/captura.png)

## Downloads

| System | Download | Notes |
|--------|----------|-------|
| **Windows** 10 (1809 or later) and 11, 64-bit | [**Libros-instalar-windows.exe**](https://github.com/ManuelAriasCalleja/libros/releases/latest/download/Libros-instalar-windows.exe) | Installer. Open it and follow the steps; no administrator rights needed. |
| **Linux** x86_64 (Debian 12, Ubuntu 24.04, Fedora, or later) | [**Libros-instalar-linux.run**](https://github.com/ManuelAriasCalleja/libros/releases/latest/download/Libros-instalar-linux.run) | Installer. Run it with `sh Libros-instalar-linux.run`; no root needed. |
| **Linux** x86_64, without installing | [**Libros-linux-x86_64.tar.gz**](https://github.com/ManuelAriasCalleja/libros/releases/latest/download/Libros-linux-x86_64.tar.gz) | Portable: extract it anywhere and run `libros`. |

> These links always download the latest version. Previous versions and release notes are on the
> [releases page](https://github.com/ManuelAriasCalleja/libros/releases).

The program follows the language of your system, and you can change it in *Preferences*. The Windows installer is in the
same six languages; the Linux installer, in English and Spanish.

## Features

- **All your collections in one catalog.** Add as many folders as you like. Books on a disconnected drive stay
  in the catalog, marked as unavailable.
- **Search as you type**, with filters by collection, folder, format, language, tag, year, author and series.
  Searches can be saved.
- **Many formats.** It reads the details inside EPUB, MOBI, AZW3, FB2, PDF and comic files, and catalogs others
  (DjVu, DOCX, ODT, RTF, CHM, LIT, ZIP, RAR…) by file name. It also uses the details in Calibre libraries.
- **Edit details** of one or many books. Your changes are kept in the catalog, not in the files, and a new scan
  never overwrites them.
- **Find duplicates**, group them, and merge different spellings of the same author. Nothing is grouped without
  asking you.
- **Remove duplicate files** in bulk: the formats you do not want, all but the one with a cover or the largest, or
  all but one of the identical ones. You see the list first, and at least one file of each book always stays. They go
  to the trash; where there is none, such as network folders, they are deleted for good, and the program warns you first.
- **Remove files with problems** by kind of problem: empty, damaged, copy-protected, or not what their type says. They
  are read again just before, and the same rules apply: you see the list first, and they go to the trash.
- **Undo and redo**, even after closing the program.
- **Copy to an e-reader** connected as a USB drive: Kindle, Kobo, PocketBook, Tolino or Nook. Files are not
  converted, and devices that connect through MTP, such as recent Kindles, are not supported.
- **Convert to EPUB** from MOBI, AZW3, FB2, DOCX, PDF and other formats, using [Calibre](https://calibre-ebook.com). If you
  do not have it, the program explains how to install it. The converted copies go to a separate folder, wherever
  you choose, and appear in the catalog, where each one can be joined to its original. The originals are not touched.
  Copy-protected books cannot be converted.
- **Open each book with the right program**, chosen among the ones you have installed.
- **Automatic backups** of the catalog, and **export** to CSV or JSON.

Libros searches titles, authors and other details, not the text of the books.

## Installing on Windows

Open the downloaded file and follow the steps. The installer is not signed, so Windows may show *“Windows
protected your PC”*: click **More info**, then **Run anyway**.

## Installing on Linux

The installer puts the program in `~/.local/opt/libros` and adds its icon to the desktop and the menu:

```bash
sh Libros-instalar-linux.run               # install or update
sh Libros-instalar-linux.run --uninstall   # uninstall; ~/.local/opt/libros/desinstalar.sh also works
```

If you prefer the `.tar.gz`, its `poner-en-el-menu.sh` script adds Libros to the menu; with `--desktop`, to the
desktop as well; with `--uninstall`, it removes both.

Updating or uninstalling, on either system, does not touch your catalog or your books.

## Using it

The first time, Libros asks for the folder where your books are. After that, it updates the catalog each time it
starts.

| Key | Action |
|-----|--------|
| `Ctrl+F` | Search; then `Down` or `Enter` to go to the list |
| `Enter` | Open the book |
| `F2` | Edit details |
| `F5` | Update the catalog |
| `F7` | Copy to e-reader |
| `F8` | Convert to EPUB |
| `Ctrl+G` | Group: they are the same book |
| `Ctrl+Z` | Undo |
| `Ctrl+1` / `Ctrl+2` | Show covers / list |
| `Ctrl++` / `Ctrl+-` / `Ctrl+0` | Larger / smaller / normal text |
| `Alt++` / `Alt+-` | Larger / smaller covers |

`Ctrl` and the mouse wheel resize the covers when the pointer is over them, and the text elsewhere.

**Programs for reading.** For novels (EPUB, MOBI, AZW3, FB2), [Foliate](https://johnfactotum.github.io/foliate/)
(Linux only) and the Calibre viewer work well; for PDF and comics, Okular on Linux and SumatraPDF on Windows. If you
have several, choose one for each format in *Preferences*.

**Where the catalog is.** In `~/.local/share/libros/catalogo.sqlite` on Linux and in `%LOCALAPPDATA%\libros` on
Windows. Backups are next to it, in the `copias` folder, as gzip files.

### Command line

`libros-cli` uses the same catalog as the window. Its commands and messages are in Spanish.

```bash
libros-cli coleccion añadir <folder> "My books"   # add a collection and scan it
libros-cli escanear                               # update all collections
libros-cli buscar garcia marq                     # search
libros-cli --orden autor --limite 50 buscar faro  # search, sorted by author, 50 results
libros-cli ficha 42                               # show the details of a book
libros-cli incidencias                            # files with problems
libros-cli duplicados                             # duplicates
libros-cli exportar list.csv faro                 # export to .csv or .json; without text, every book
libros-cli copias                                 # list backups; also "copias hacer" (make one)
                                                  # and "copias recuperar <file>" (restore one)
```

Use `--catalogo <file>` for a different catalog. Exit codes: 0, success; 1, error; 2, a collection is unavailable;
3, interrupted.

## Building from source

Libros is written in C++20 with Qt 6 and SQLite. You need CMake 3.21, Ninja, Qt 6.4 or later and, on Linux, zlib (on
Windows it is downloaded when configuring). On Debian and Ubuntu:

```bash
sudo apt install cmake ninja-build qt6-base-dev qt6-tools-dev qt6-l10n-tools libqt6sql6-sqlite zlib1g-dev
cmake --preset release && cmake --build build-release && ctest --preset release
build-release/app/libros
```

On Linux, this compiles whatever has changed and installs it in `~/.local/opt/libros`, with its icon in the menu and on
the desktop. Run it again to update, or with `--uninstall` to remove it:

```bash
packaging/linux/instalar-compilado.sh
```

### Making the installers

GitHub Actions builds and tests them (`gh workflow run compilar.yml`) and keeps them as artifacts. The download links
above point to the latest release, so the files of every release must keep the same names. The Linux packages can
also be built locally with Docker:

```bash
mkdir -p salida && docker run --rm -v "$PWD":/src:ro -v "$PWD/salida":/out debian:12 \
    bash /src/packaging/linux/en-contenedor.sh 0.4.0
```

### Project documents

In Spanish: [specifications](docs/especificaciones.md), [current state](docs/estado.md) and
[database schema](docs/diseno/esquema.md).

## License

Free software under the [GNU GPL, version 3 only](LICENSE). Copyright © 2026 Manuel Arias Calleja. The libraries
included in the packages are listed in [`packaging/LICENCIAS.txt`](packaging/LICENCIAS.txt).
