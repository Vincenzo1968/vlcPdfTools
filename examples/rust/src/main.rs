use std::env;
use std::ffi::CStr;
use std::fs::File;
use std::io::{self, Write};
use std::os::raw::{c_char, c_int, c_void};
use std::path::Path;
use std::process;
use std::ptr;
use vlcpdftools::*;

struct AppState {
    min_count: u32,
    max_count: u32,
    min_length: usize,
    max_length: usize,
    rows: Vec<(String, u32, usize)>,
    out_file: Option<File>,
}

fn display_width(text: &str) -> usize {
    let mut w = 0;
    for ch in text.chars() {
        let cp = ch as u32;
        if (0x0300..=0x036F).contains(&cp) || (0x200B..=0x200F).contains(&cp) {
            continue;
        }
        if (0x1100..=0x115F).contains(&cp) || (0x2E80..=0xA4CF).contains(&cp)
            || (0xAC00..=0xD7A3).contains(&cp) || (0xF900..=0xFAFF).contains(&cp)
            || (0xFE10..=0xFE6F).contains(&cp) || (0xFF00..=0xFF60).contains(&cp)
            || (0xFFE0..=0xFFE6).contains(&cp) || (0x20000..=0x2FA1F).contains(&cp)
        {
            w += 2;
        } else {
            w += 1;
        }
    }
    w
}

extern "C" fn on_page_text(_: *mut c_void, _: *const c_char, _: i32, text: *const c_char, byte_len: usize) -> c_int {
    if !text.is_null() && byte_len > 0 {
        let slice = unsafe { std::slice::from_raw_parts(text as *const u8, byte_len) };
        let _ = io::stdout().write_all(slice);
        let _ = io::stdout().flush();
    }
    0
}

extern "C" fn on_word_found(user_data: *mut c_void, file_path: *const c_char, page_number: i32, word: *const c_char) -> c_int {
    let ctx = user_data as *const Context;
    let f = unsafe { CStr::from_ptr(file_path).to_string_lossy() };
    let w = unsafe { CStr::from_ptr(word).to_string_lossy() };
    let n = unsafe { vlcpdf_GetLastMatchCount(ctx) };
    println!("  '{}' found in '{}' on page {} ({} occurrence{})", w, f, page_number, n, if n == 1 { "" } else { "s" });
    0
}

extern "C" fn on_message(_: *mut c_void, level: c_int, _: *const c_char, message: *const c_char) {
    if !message.is_null() {
        let msg = unsafe { CStr::from_ptr(message).to_string_lossy() };
        match level {
            1 => eprint!("WARNING: {}", msg),
            2 => eprint!("ERROR: {}", msg),
            _ => {}
        }
    }
}

extern "C" fn on_object_data(_: *mut c_void, _: *const c_char, _: i32, _: i32, data: *const u8, byte_len: usize) -> c_int {
    if !data.is_null() && byte_len > 0 {
        let slice = unsafe { std::slice::from_raw_parts(data, byte_len) };
        if io::stdout().write_all(slice).is_err() {
            return 0;
        }
        let _ = io::stdout().flush();
    }
    1
}

extern "C" fn on_qdf_data(user_data: *mut c_void, _: *const c_char, data: *const u8, byte_len: usize) -> c_int {
    if !data.is_null() && byte_len > 0 {
        let state = unsafe { &mut *(user_data as *mut AppState) };
        let slice = unsafe { std::slice::from_raw_parts(data, byte_len) };
        if let Some(ref mut f) = state.out_file {
            if f.write_all(slice).is_err() { return 0; }
        } else if io::stdout().write_all(slice).is_err() {
            return 0;
        }
    }
    1
}

extern "C" fn on_word_count(user_data: *mut c_void, _: *const c_char, word: *const c_char, count: u32) -> c_int {
    let state = unsafe { &mut *(user_data as *mut AppState) };
    if (state.min_count > 0 && count < state.min_count) || (state.max_count > 0 && count > state.max_count) {
        return 0;
    }
    let w = unsafe { CStr::from_ptr(word).to_string_lossy().into_owned() };
    let char_len = w.chars().count();
    if (state.min_length > 0 && char_len < state.min_length) || (state.max_length > 0 && char_len > state.max_length) {
        return 0;
    }
    let dw = display_width(&w);
    state.rows.push((w, count, dw));
    0
}

fn parse_range(s: &str) -> Option<(u32, u32)> {
    let (a, b) = s.split_once('-')?;
    let min_v: u32 = a.parse().ok()?;
    let max_v: u32 = b.parse().ok()?;
    if min_v >= 1 && max_v >= min_v { Some((min_v, max_v)) } else { None }
}

fn main() {
    let args: Vec<String> = env::args().skip(1).collect();
    if args.is_empty() {
        eprintln!("Usage: vlcpdftools-rust <file.pdf|dir> [words] [--extractwordsfrom] [-c=N | --min-max-count=MIN-MAX] [-l=N | --min-max-length=MIN-MAX]");
        process::exit(1);
    }

    let mut match_mode = MatchMode::WholeWord;
    let mut layout = 0;
    let mut show_object: Option<i32> = None;
    let mut raw_stream = 0;
    let mut qdf = false;
    let mut out_path: Option<String> = None;
    let mut extract_words = false;
    let mut word_order = WordOrder::Freq;
    let mut state = AppState { min_count: 0, max_count: 0, min_length: 0, max_length: 0, rows: Vec::new(), out_file: None };
    let mut positional: Vec<String> = Vec::new();

    for a in &args {
        if a == "--prefix" { match_mode = MatchMode::Prefix; }
        else if a == "--suffix" { match_mode = MatchMode::Suffix; }
        else if a == "--contains" { match_mode = MatchMode::Contains; }
        else if a == "--layout" { layout = 1; }
        else if a == "--raw-stream" { raw_stream = 1; }
        else if a == "--qdf" { qdf = true; }
        else if a == "--extractwordsfrom" { extract_words = true; }
        else if a == "--word-order=alpha" { word_order = WordOrder::Alpha; }
        else if a == "--word-order=freq" { word_order = WordOrder::Freq; }
        else if let Some(v) = a.strip_prefix("--show-object=") { show_object = v.parse().ok(); }
        else if let Some(v) = a.strip_prefix("-o=") { out_path = Some(v.to_string()); }
        else if let Some(v) = a.strip_prefix("--min-count=").or_else(|| a.strip_prefix("-c=")).or_else(|| a.strip_prefix("-c")) {
            if state.max_count > 0 { eprintln!("Error: '-c (--min-count)' and '--min-max-count' cannot be used together"); process::exit(1); }
            state.min_count = v.parse::<u32>().ok().filter(|&n| n >= 1).unwrap_or_else(|| { eprintln!("Error: invalid min-count '{}'", v); process::exit(1); });
        } else if let Some(v) = a.strip_prefix("--min-length=").or_else(|| a.strip_prefix("-l=")).or_else(|| a.strip_prefix("-l")) {
            if state.max_length > 0 { eprintln!("Error: '-l (--min-length)' and '--min-max-length' cannot be used together"); process::exit(1); }
            state.min_length = v.parse::<usize>().ok().filter(|&n| n >= 1).unwrap_or_else(|| { eprintln!("Error: invalid min-length '{}'", v); process::exit(1); });
        }
        else if let Some(v) = a.strip_prefix("--min-max-count=") {
            let (mn, mx) = parse_range(v).unwrap_or_else(|| { eprintln!("Invalid --min-max-count: {}", v); process::exit(1); });
            if state.min_count > 0 && state.max_count == 0 { eprintln!("Error: '-c (--min-count)' and '--min-max-count' cannot be used together"); process::exit(1); }
            state.min_count = mn; state.max_count = mx;
        } else if let Some(v) = a.strip_prefix("--min-max-length=") {
            let (mn, mx) = parse_range(v).unwrap_or_else(|| { eprintln!("Invalid --min-max-length: {}", v); process::exit(1); });
            if state.min_length > 0 && state.max_length == 0 { eprintln!("Error: '-l (--min-length)' and '--min-max-length' cannot be used together"); process::exit(1); }
            state.min_length = mn as usize; state.max_length = mx as usize;
        } else {
            positional.push(a.clone());
        }
    }

    if !extract_words && (state.min_count > 0 || state.min_length > 0) {
        eprintln!("Error: word count and length filters can only be used together with '--extractwordsfrom'");
        process::exit(1);
    }
    if positional.is_empty() { process::exit(1); }
    unsafe { if Status::from_code(vlcpdf_Init()) != Status::Ok { process::exit(1); } }
    eprintln!("libvlcpdftools {}", version());

    let ctx = unsafe { vlcpdf_CreateContext() };
    if ctx.is_null() { unsafe { vlcpdf_Shutdown() }; process::exit(1); }

    let target = &positional[0];
    let c_target = c_str(target).unwrap();

    let status = unsafe {
        vlcpdf_SetMessageCallback(ctx, Some(on_message), ptr::null_mut());
        vlcpdf_SetOptionInt(ctx, OptionKey::Layout as c_int, layout);
        vlcpdf_SetOptionInt(ctx, OptionKey::MatchMode as c_int, match_mode as i64);

        let decode_stream = if raw_stream != 0 { 0 } else { 1 };
        if let Some(obj_num) = show_object {
            vlcpdf_GetObject(ctx, c_target.as_ptr(), obj_num, decode_stream, Some(on_object_data), ptr::null_mut())
        } else if qdf {
            if let Some(ref p) = out_path { state.out_file = Some(File::create(p).expect("Cannot create QDF file")); }
            vlcpdf_ExportQdf(ctx, c_target.as_ptr(), decode_stream, Some(on_qdf_data), &mut state as *mut _ as *mut c_void)
        } else if extract_words {
            let st = vlcpdf_ExtractWords(ctx, c_target.as_ptr(), word_order as c_int, Some(on_word_count), &mut state as *mut _ as *mut c_void);
            if Status::from_code(st) == Status::Ok || Status::from_code(st) == Status::FileErrors {
                let col_w = state.rows.iter().map(|r| r.2).max().unwrap_or(4).max(4);
                println!("{}", "=".repeat(col_w + 12));
                println!("EXTRACTED WORDS FROM: {}", target);
                println!("{}", "=".repeat(col_w + 12));
                println!("{:<width$} |  COUNT |", "WORD", width = col_w);
                println!("{}", "-".repeat(col_w + 12));
                let mut out = io::stdout().lock();
                for (w, cnt, dw) in &state.rows {
                    if writeln!(out, "{}{} | {:>6} |", w, " ".repeat(col_w.saturating_sub(*dw)), cnt).is_err() { break; }
                }
            }
            st
        } else if positional.len() >= 2 {
            let c_words = c_str(&positional[1]).unwrap();
            vlcpdf_SetSearchWords(ctx, c_words.as_ptr());
            vlcpdf_SetWordFoundCallback(ctx, Some(on_word_found), ctx as *mut c_void);
            if Path::new(target).is_dir() { vlcpdf_ProcessDirectory(ctx, c_target.as_ptr(), 1) }
            else { vlcpdf_ProcessFile(ctx, c_target.as_ptr()) }
        } else {
            vlcpdf_SetPageTextCallback(ctx, Some(on_page_text), ptr::null_mut());
            vlcpdf_ProcessFile(ctx, c_target.as_ptr())
        }
    };

    let st_enum = Status::from_code(status);
    if st_enum != Status::Ok && st_enum != Status::Encrypted && st_enum != Status::Cancelled {
        unsafe {
            let err_ptr = vlcpdf_GetLastError(ctx);
            let msg = if err_ptr.is_null() || *err_ptr == 0 { CStr::from_ptr(vlcpdf_StatusString(status as c_int)).to_string_lossy() }
                      else { CStr::from_ptr(err_ptr).to_string_lossy() };
            eprintln!("Error: {}", msg);
            vlcpdf_DestroyContext(ctx);
            vlcpdf_Shutdown();
        }
        process::exit(1);
    }

    unsafe { vlcpdf_DestroyContext(ctx); vlcpdf_Shutdown(); }
}
