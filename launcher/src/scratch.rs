use std::fs;
use std::path::PathBuf;
use std::sync::atomic::{AtomicU32, Ordering};

pub struct Scratch(pub PathBuf);

impl Scratch {
    pub fn new(tag: &str) -> Self {
        static SEQ: AtomicU32 = AtomicU32::new(0);
        loop {
            let n = SEQ.fetch_add(1, Ordering::Relaxed);
            let dir = std::env::temp_dir().join(format!("command-center-test-{}-{tag}-{n}", std::process::id()));
            match fs::create_dir(&dir) {
                Ok(()) => return Self(dir),
                Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => continue,
                Err(e) => panic!("cannot create {}: {e}", dir.display()),
            }
        }
    }
}

impl Drop for Scratch {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.0);
    }
}

#[test]
fn same_tag_folders_are_independent_in_either_drop_order() {
    for reverse in [false, true] {
        let first = Scratch::new("repeat");
        fs::write(first.0.join("marker"), "first").unwrap();
        let second = Scratch::new("repeat");
        fs::write(second.0.join("marker"), "second").unwrap();
        assert_eq!(fs::read_to_string(first.0.join("marker")).unwrap(), "first");
        let (old, live, expected) = if reverse { (second, first, "first") } else { (first, second, "second") };
        let path = old.0.clone();
        drop(old);
        assert!(!path.exists());
        assert_eq!(fs::read_to_string(live.0.join("marker")).unwrap(), expected);
    }
}
