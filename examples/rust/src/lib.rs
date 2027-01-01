use std::ffi::{CStr, CString};
use std::os::raw::{c_char, c_int, c_void};

#[repr(C)]
#[derive(Debug, Copy, Clone, PartialEq, Eq)]
pub enum Status {
    Ok = 0,
    InvalidArgument = 1,
    OutOfMemory = 2,
    FileOpen = 3,
    NotAPdf = 4,
    Corrupted = 5,
    Encrypted = 6,
    Unsupported = 7,
    Cancelled = 8,
    FileErrors = 9,
    Internal = 99,
}

impl Status {
    pub fn from_code(code: c_int) -> Self {
        match code {
            0 => Status::Ok,
            1 => Status::InvalidArgument,
            2 => Status::OutOfMemory,
            3 => Status::FileOpen,
            4 => Status::NotAPdf,
            5 => Status::Corrupted,
            6 => Status::Encrypted,
            7 => Status::Unsupported,
            8 => Status::Cancelled,
            9 => Status::FileErrors,
            _ => Status::Internal,
        }
    }
}

#[repr(C)]
#[derive(Debug, Copy, Clone, PartialEq, Eq)]
pub enum MessageLevel {
    Info = 0,
    Warning = 1,
    Error = 2,
}

#[repr(C)]
#[derive(Debug, Copy, Clone, PartialEq, Eq)]
pub enum OptionKey {
    SortGlyphs = 1,
    ShowErrors = 2,
    ShowWarnings = 3,
    MatchMode = 4,
    Layout = 5,
    Dehyphenate = 6,
}

#[repr(C)]
#[derive(Debug, Copy, Clone, PartialEq, Eq)]
pub enum MatchMode {
    WholeWord = 0,
    Prefix = 1,
    Suffix = 2,
    Contains = 3,
}

#[repr(C)]
#[derive(Debug, Copy, Clone, PartialEq, Eq)]
pub enum WordOrder {
    Freq = 0,
    Alpha = 1,
}

#[repr(C)]
pub struct Context {
    _private: [u8; 0],
}

pub type PageTextCallback = extern "C" fn(*mut c_void, *const c_char, i32, *const c_char, usize) -> c_int;
pub type WordFoundCallback = extern "C" fn(*mut c_void, *const c_char, i32, *const c_char) -> c_int;
pub type MessageCallback = extern "C" fn(*mut c_void, c_int, *const c_char, *const c_char);
pub type ObjectDataCallback = extern "C" fn(*mut c_void, *const c_char, i32, i32, *const u8, usize) -> c_int;
pub type QdfDataCallback = extern "C" fn(*mut c_void, *const c_char, *const u8, usize) -> c_int;
pub type WordCountCallback = extern "C" fn(*mut c_void, *const c_char, *const c_char, u32) -> c_int;

#[link(name = "vlcpdftools")]
extern "C" {
    pub fn vlcpdf_GetVersion() -> *const c_char;
    pub fn vlcpdf_StatusString(status: c_int) -> *const c_char;
    pub fn vlcpdf_GetLastError(ctx: *const Context) -> *const c_char;
    pub fn vlcpdf_Init() -> c_int;
    pub fn vlcpdf_Shutdown();
    pub fn vlcpdf_CreateContext() -> *mut Context;
    pub fn vlcpdf_DestroyContext(ctx: *mut Context);
    pub fn vlcpdf_SetPageTextCallback(ctx: *mut Context, cb: Option<PageTextCallback>, user_data: *mut c_void);
    pub fn vlcpdf_SetWordFoundCallback(ctx: *mut Context, cb: Option<WordFoundCallback>, user_data: *mut c_void);
    pub fn vlcpdf_SetMessageCallback(ctx: *mut Context, cb: Option<MessageCallback>, user_data: *mut c_void);
    pub fn vlcpdf_SetSearchWords(ctx: *mut Context, utf8_words: *const c_char) -> c_int;
    pub fn vlcpdf_GetLastMatchCount(ctx: *const Context) -> u32;
    pub fn vlcpdf_SetOptionInt(ctx: *mut Context, option: c_int, value: i64) -> c_int;
    pub fn vlcpdf_ProcessFile(ctx: *mut Context, utf8_path: *const c_char) -> c_int;
    pub fn vlcpdf_ProcessDirectory(ctx: *mut Context, utf8_dir: *const c_char, recursive: i32) -> c_int;
    pub fn vlcpdf_GetObject(ctx: *mut Context, utf8_path: *const c_char, obj_num: i32, decode_stream: i32, cb: Option<ObjectDataCallback>, user_data: *mut c_void) -> c_int;
    pub fn vlcpdf_ExportQdf(ctx: *mut Context, utf8_path: *const c_char, decode_streams: i32, cb: Option<QdfDataCallback>, user_data: *mut c_void) -> c_int;
    pub fn vlcpdf_ExtractWords(ctx: *mut Context, utf8_path: *const c_char, order: c_int, cb: Option<WordCountCallback>, user_data: *mut c_void) -> c_int;
}

pub fn version() -> String {
    unsafe {
        let ptr = vlcpdf_GetVersion();
        if ptr.is_null() { String::new() } else { CStr::from_ptr(ptr).to_string_lossy().into_owned() }
    }
}

pub fn c_str(s: &str) -> Result<CString, String> {
    CString::new(s).map_err(|_| "Interior NUL byte in string".to_string())
}
