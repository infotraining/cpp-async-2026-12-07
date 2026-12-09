# libuv basics

This CMake project demonstrates libuv's event loop with two programs:

- `libuv_timer` starts a repeating timer, prints three ticks, and closes the timer.
- `libuv_file <path> [path ...]` asynchronously opens and reads files in chunks
  using one shared event loop, writes their contents to standard output, and
  closes them. With multiple files, chunks may appear in any order or interleave.

Open the parent project in VS Code and configure it with a C++23 compiler. Its
dependency setup supplies libuv. Build the examples and pass one or more file
paths to `libuv_file`.

The project also provides CTest cases for reading two files and handling a
missing file. Run them using the CMake Tools test interface.
