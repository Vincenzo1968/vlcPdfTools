# Rust FFI Example for libvlcpdftools

Zero-dependency Rust FFI binding (src/lib.rs) and CLI example (src/main.rs).

Build from the repository root after building libvlcpdftools:

  RUSTFLAGS="-L native=$(pwd)/src/.libs" cargo build --release --manifest-path examples/rust/Cargo.toml

Run:

  LD_LIBRARY_PATH=./src/.libs ./examples/rust/target/release/vlcpdftools-rust file.pdf --extractwordsfrom --min-max-count=2-5 --min-max-length=8-13
