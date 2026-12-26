//! Icon packs: one zip that holds the animations, a moving preview of each, and who made them.

use lva_engine::codec::decode;
use lva_engine::export::{self, c_name, Item};
use lva_engine::Result;
use serde::{Deserialize, Serialize};
use std::io::{Cursor, Read, Write};
use zip::{write::SimpleFileOptions, ZipArchive, ZipWriter};

const MOST_ICONS: usize = 500;
const MOST_BYTES: u64 = 16 << 20;

#[derive(Default)]
pub struct Pack {
    pub about: About,
    pub icons: Vec<Icon>,
}

#[derive(Clone, Default, Serialize, Deserialize)]
#[serde(default)]
pub struct About {
    pub name: String,
    pub author: String,
    pub licence: String,
}

#[derive(Clone)]
pub struct Icon {
    pub name: String,
    pub widgets: String,
    pub lva: Vec<u8>,
}

#[derive(Serialize, Deserialize)]
struct Listing {
    format: u32,
    #[serde(flatten)]
    about: About,
    icons: Vec<Entry>,
}

#[derive(Serialize, Deserialize)]
struct Entry {
    name: String,
    file: String,
    #[serde(default)]
    widgets: String,
    #[serde(default)]
    w: usize,
    #[serde(default)]
    h: usize,
    #[serde(default)]
    frames: usize,
    #[serde(default)]
    frame_ms: u16,
}

impl Pack {
    /// Adds an animation under a name nothing else in the pack uses.
    pub fn add(&mut self, name: &str, widgets: &str, lva: Vec<u8>) -> Result<()> {
        decode(&lva)?;
        if self.icons.len() >= MOST_ICONS {
            return Err(format!("A pack holds up to {MOST_ICONS} animations."));
        }
        let base = c_name(name);
        let name = (1..).map(|n| if n == 1 { base.clone() } else { format!("{base}_{n}") })
            .find(|n| self.icons.iter().all(|i| !i.name.eq_ignore_ascii_case(n))).unwrap();
        self.icons.push(Icon { name, widgets: widgets.into(), lva });
        Ok(())
    }

    pub fn items(&self) -> Vec<Item<'_>> {
        self.icons.iter().map(|i| Item { name: &i.name, widgets: &i.widgets, lva: &i.lva }).collect()
    }

    pub fn save(&self) -> Result<Vec<u8>> {
        let mut icons = Vec::new();
        let mut z = ZipWriter::new(Cursor::new(Vec::new()));
        let bad = |e: &dyn std::fmt::Display| format!("could not make the pack: {e}");
        let mut put = |name: &str, data: &[u8]| -> Result<()> {
            z.start_file(name, SimpleFileOptions::default()).map_err(|e| bad(&e))?;
            z.write_all(data).map_err(|e| bad(&e))
        };
        for i in &self.icons {
            let c = decode(&i.lva)?;
            let file = format!("{}.lva", i.name);
            put(&file, &i.lva)?;
            put(&format!("previews/{}.gif", i.name), &export::gif(&i.lva)?)?;
            icons.push(Entry { name: i.name.clone(), file, widgets: i.widgets.clone(), w: c.w, h: c.h, frames: c.frames.len(), frame_ms: c.frame_ms });
        }
        let list = Listing { format: 1, about: self.about.clone(), icons };
        put("pack.json", &serde_json::to_vec_pretty(&list).map_err(|e| bad(&e))?)?;
        Ok(z.finish().map_err(|e| bad(&e))?.into_inner())
    }

    pub fn open(data: &[u8]) -> Result<Pack> {
        let not = || "That is not an icon pack made by this app.".to_string();
        let mut z = ZipArchive::new(Cursor::new(data)).map_err(|_| not())?;
        let mut get = |name: &str| -> Result<Vec<u8>> {
            let mut out = Vec::new();
            let n = z.by_name(name).map_err(|_| not())?.take(MOST_BYTES + 1).read_to_end(&mut out).map_err(|_| not())?;
            if n as u64 > MOST_BYTES { Err("Something in that pack is far too large.".into()) } else { Ok(out) }
        };
        let list: Listing = serde_json::from_slice(&get("pack.json")?).map_err(|_| not())?;
        if list.format != 1 {
            return Err("That pack was made by a newer version of this app.".into());
        }
        let mut p = Pack { about: list.about, icons: vec![] };
        for e in list.icons {
            p.add(&e.name, &e.widgets, get(&e.file)?)?;
        }
        Ok(p)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use lva_engine::codec::{encode_best, Clip};

    #[test]
    fn packs_open_again_and_names_stay_unique() {
        let lva = encode_best(&Clip { w: 10, h: 10, frame_ms: 80, looped: true, palette: vec![[0; 4], [1, 2, 3, 255]], frames: vec![vec![0; 100], vec![1; 100]] }, Default::default()).unwrap();
        let mut p = Pack { about: About { name: "Farm".into(), author: "Me".into(), licence: "CC0".into() }, icons: vec![] };
        p.add("../dig man", "Worker", lva.clone()).unwrap();
        p.add("../DIG man", "", lva.clone()).unwrap();
        let q = Pack::open(&p.save().unwrap()).unwrap();
        assert_eq!(q.icons.iter().map(|i| i.name.as_str()).collect::<Vec<_>>(), ["___dig_man", "___DIG_man_2"]);
        assert_eq!((q.about.name.as_str(), q.icons[0].widgets.as_str(), &q.icons[1].lva), ("Farm", "Worker", &lva));
        assert!(Pack::open(b"nope").is_err());
    }
}
