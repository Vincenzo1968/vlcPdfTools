use std::ffi::{CStr, CString};
use std::os::raw::{c_char, c_int, c_void};

#[repr(C)]
#[derive(Debug, Copy, Clone, PartialEq, Eq)]
pub enum Status {
    Ok = 0,
    ErrNullArg = 1,
    ErrInvalidArg = 2,
    ErrIo = 3,
    ErrMemory = 4,
    ErrParse = 5,
    ErrEncrypted = 6,
    ErrWrongPassword = 7,
    ErrAborted = 8,
    ErrInternal = 9,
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
pub type MessageCallback = extern "C" fn(*mut c_void, MessageLevel, *const c_char, *const c_char);
pub type ObjectDataCallback = extern "C" fn(*mut c_void, *const c_char, u32, u32, *const u8, usize) -> c_int;
pub type QdfDataCallback = extern "C" fn(*mut c_void, *const c_char, *const u8, usize) -> c_int;
pub type WordCountCallback = extern "C" fn(*mut c_void, *const c_char, *const c_char, u32) -> c_int;

#[link(name = "vlcpdftools")]
extern "C" {
    pub fn vlcpdf_GetVersion() -> *const c_char;
    pub fn vlcpdf_StatusString(status: Status) -> *const c_char;
    pub fn vlcpdf_GetLastError(ctx: *const Context) -> *const c_char;
    pub fn vlcpdf_Init() -> Status;
    pub fn vlcpdf_Shutdown();
    pub fn vlcpdf_CreateContext() -> *mut Context;
    pub fn vlcpdf_DestroyContext(ctx: *mut Context);
    pub fn vlcpdf_SetPageTextCallback(ctx: *mut Context, cb: Option<PageTextCallback>, user_data: *mut c_void);
    pub fn vlcpdf_SetWordFoundCallback(ctx: *mut Context, cb: Option<WordFoundCallback>, user_data: *mut c_void);
    pub fn vlcpdf_SetMessageCallback(ctx: *mut Context, cb: Option<MessageCallback>, user_data: *mut c_void);
    pub fn vlcpdf_SetSearchWords(ctx: *mut Context, utf8_words: *const c_char) -> Status;
    pub fn vlcpdf_GetLastMatchCount(ctx: *const Context) -> u32;
    pub fn vlcpdf_SetOptionInt(ctx: *mut Context, option: OptionKey, value: i64) -> Status;
    pub fn vlcpdf_ProcessFile(ctx: *mut Context, utf8_path: *const c_char) -> Status;
    pub fn vlcpdf_ProcessDirectory(ctx: *mut Context, utf8_dir: *const c_char, recursive: i32) -> Status;
    pub fn vlcpdf_GetObject(ctx: *mut Context, utf8_path: *const c_char, obj_num: u32, raw_stream: i32, cb: Option<ObjectDataCallback>, user_data: *mut c_void) -> Status;
    pub fn vlcpdf_ExportQdf(ctx: *mut Context, utf8_path: *const c_char, cb: Option<QdfDataCallback>, user_data: *mut c_void) -> Status;
    pub fn vlcpdf_ExtractWords(ctx: *mut Context, utf8_path: *const c_char, order: WordOrder, cb: Option<WordCountCallback>, user_data: *mut c_void) -> Status;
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
