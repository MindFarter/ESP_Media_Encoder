//! Turns frames of flat 2D artwork into tiny `.lva` animations for LVGL 9.
//! Works on bytes and pixels only, so it can also be compiled for a web page.

pub mod codec;
pub mod export;
pub mod film;
pub mod jpeg;
pub mod motion;
pub mod palette;
pub mod picture;
pub mod pipeline;
mod smart;

pub type Result<T> = std::result::Result<T, String>;
