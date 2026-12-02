//! How much each tile is used, so the pads can put the most-used tools first.
//!
//! Each press adds 1 to the tile's score; scores halve every 7 days, so what you use now
//! outranks what you used a lot last month. Kept in sw-pad-usage.txt next to the exe
//! ("<tile id> <score> <unix seconds of last update>" per line).

use std::{
    collections::HashMap,
    path::PathBuf,
    time::{SystemTime, UNIX_EPOCH},
};

const HALF_LIFE_SECS: f64 = 7.0 * 24.0 * 3600.0;

pub struct Usage {
    path: PathBuf,
    scores: HashMap<String, (f64, u64)>,
}

fn now() -> u64 {
    SystemTime::now().duration_since(UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0)
}

fn decayed(score: f64, since: u64, at: u64) -> f64 {
    score * 0.5f64.powf(at.saturating_sub(since) as f64 / HALF_LIFE_SECS)
}

impl Usage {
    pub fn load(path: PathBuf) -> Self {
        let mut scores = HashMap::new();
        if let Ok(text) = std::fs::read_to_string(&path) {
            for line in text.lines() {
                let mut p = line.split_whitespace();
                if let (Some(id), Some(s), Some(t)) = (p.next(), p.next(), p.next()) {
                    if let (Ok(s), Ok(t)) = (s.parse::<f64>(), t.parse::<u64>()) {
                        scores.insert(id.to_string(), (s, t));
                    }
                }
            }
        }
        Self { path, scores }
    }

    /// One press of `id`.
    pub fn record(&mut self, id: &str) {
        let t = now();
        let e = self.scores.entry(id.to_string()).or_insert((0.0, t));
        *e = (decayed(e.0, e.1, t) + 1.0, t);
        self.save();
    }

    /// Current score of `id` (0 if never used).
    pub fn score(&self, id: &str) -> f64 {
        self.scores.get(id).map_or(0.0, |&(s, t)| decayed(s, t, now()))
    }

    fn save(&self) {
        let mut lines: Vec<String> = self.scores.iter().map(|(id, (s, t))| format!("{id} {s:.4} {t}")).collect();
        lines.sort();
        let _ = std::fs::write(&self.path, lines.join("\n"));
    }
}
