// One file per worker. Stdout carries only bounded, length-prefixed JSON.
mod samples;
mod sheets;
mod text;

use serde_json::{Value, json};
use std::{
    fs,
    io::{self, Read, Write},
    os::unix::fs::OpenOptionsExt,
    path::{Path, PathBuf},
};
type Result<T> = std::result::Result<T, String>;
fn err(e: impl std::fmt::Display) -> String {
    e.to_string()
}
fn field<'a>(v: &'a Value, k: &str) -> Result<&'a str> {
    v[k].as_str().ok_or_else(|| format!("Missing {k}"))
}
fn index(v: &Value, k: &str) -> Result<usize> {
    v[k].as_u64()
        .map(|n| n as usize)
        .ok_or_else(|| format!("Missing {k}"))
}
const MAX: usize = 16 << 20;

#[derive(Clone)]
enum Model {
    Book(oelxlsx::model::Workbook),
    Doc(Value),
    Deck(oelpptx::Deck),
}
impl Model {
    fn load(kind: &str, src: Option<&[u8]>) -> Result<Self> {
        Ok(match (kind, src) {
            ("xlsx", Some(b)) => Self::Book(oelxlsx::import_xlsx(b)?),
            ("xlsx", None) => Self::Book(oelxlsx::new_workbook()),
            ("docx", Some(b)) => Self::Doc(oeldocx::import_docx(b)?.json),
            ("docx", None) => Self::Doc(oeldocx::new_document().json),
            ("pptx", Some(b)) => Self::Deck(oelpptx::import_pptx(b)?.deck),
            ("pptx", None) => Self::Deck(oelpptx::new_deck().deck),
            _ => return Err("Choose an XLSX, DOCX or PPTX file".into()),
        })
    }
    fn edit(&mut self, cmd: &Value) -> Result<()> {
        if let Some(s) = cmd["text"].as_str() {
            if s.chars().count() > 32000 || s.chars().any(|c| c.is_control()) {
                return Err("Use a single line of up to 32,000 characters".into());
            }
        }
        match self {
            Self::Book(w) => sheets::update(w, cmd),
            Self::Doc(d) => text::edit_doc(d, cmd),
            Self::Deck(d) => text::edit_slide(d, cmd),
        }
    }
    fn export(&self, src: Option<&[u8]>) -> Result<Vec<u8>> {
        match self {
            Self::Book(w) => oelxlsx::export_xlsx(w, src),
            Self::Doc(d) => oeldocx::export_docx(d, src, Default::default()),
            Self::Deck(d) => oelpptx::export_pptx(d, src, Default::default()),
        }
    }
    fn view(&mut self, sheet: &Value) -> Result<Value> {
        match self {
            Self::Book(w) => {
                let calc = sheets::recalc(w)?;
                sheets::view(w, &calc, sheet)
            }
            Self::Doc(d) => text::doc_view(d),
            Self::Deck(d) => Ok(text::slide_view(d)),
        }
    }
}

fn read_source(path: &str) -> Result<Vec<u8>> {
    let f = fs::File::open(path).map_err(err)?;
    if !f.metadata().map_err(err)?.is_file() {
        return Err("Select a regular file".into());
    }
    let mut b = Vec::new();
    f.take((MAX + 1) as u64).read_to_end(&mut b).map_err(err)?;
    if b.len() > MAX {
        return Err("File larger than 16 MiB".into());
    }
    let mut archive = zip::ZipArchive::new(io::Cursor::new(&b)).map_err(err)?;
    if archive.len() > 4096 {
        return Err("Too many parts".into());
    }
    let mut left = 64u64 << 20;
    for i in 0..archive.len() {
        let part = archive.by_index(i).map_err(err)?;
        let name = part.name().to_ascii_lowercase();
        if name.contains("vbaproject") || name.starts_with("_xmlsignatures/") {
            return Err("Signed and macro files are unsupported".into());
        }
        left = left
            .checked_sub(part.size())
            .ok_or("Expanded file larger than 64 MiB")?;
        if name.starts_with("xl/worksheets/")
            || name == "xl/workbook.xml"
            || name == "word/settings.xml"
        {
            let mut xml = String::new();
            part.take((64 << 20) + 1)
                .read_to_string(&mut xml)
                .map_err(err)?;
            let doc = oel_opc::xml::XDocument::parse(&xml).map_err(|_| "Invalid Office XML")?;
            let protected = doc.root.elements().any(|element| match element.local() {
                "sheetProtection" => true,
                "documentProtection" => !element.attrs.is_empty(),
                "workbookProtection" => !element.attrs.is_empty(),
                _ => false,
            });
            if protected {
                return Err("Protected files are unsupported".into());
            }
        }
    }
    drop(archive);
    Ok(b)
}

// Publish only complete files. A hard link fails atomically if someone else
// already created the destination. Replacement is reserved for private drafts.
fn write_file(path: &Path, b: &[u8], replace: bool) -> Result<()> {
    let dir = path
        .parent()
        .filter(|d| !d.as_os_str().is_empty())
        .unwrap_or(Path::new("."));
    let tmp = dir.join(format!(".ztoffice-{}.tmp", std::process::id()));
    let mut f = fs::OpenOptions::new()
        .write(true)
        .create_new(true)
        .mode(0o600)
        .open(&tmp)
        .map_err(err)?;
    let result = (|| -> io::Result<()> {
        f.write_all(b)?;
        f.sync_all()?;
        if replace {
            fs::rename(&tmp, path)?
        } else {
            fs::hard_link(&tmp, path)?;
        }
        fs::File::open(dir)?.sync_all()
    })();
    let _ = fs::remove_file(&tmp);
    result.map_err(err)
}

struct Session {
    kind: String,
    base: Model,
    src: Option<Vec<u8>>,
    draft: PathBuf,
    edits: Vec<Value>,
    cursor: usize,
    rev: usize,
    saved: Option<usize>,
}
impl Session {
    fn open(q: &Value) -> Result<Self> {
        let src = q["path"].as_str().map(read_source).transpose()?;
        let kind = field(q, "kind")?.to_string();
        let mut base = Model::load(&kind, src.as_deref())?;
        if src.is_none() && q["sample"] == true {
            samples::fill(&mut base, q["fr"] == true)?;
        }
        let saved = if q["recovery"] == true {
            None
        } else {
            src.as_ref().map(|_| 0)
        };
        Ok(Self {
            kind,
            base,
            src,
            draft: field(q, "draft")?.into(),
            edits: vec![],
            cursor: 0,
            rev: 0,
            saved,
        })
    }

    fn handle(&mut self, q: &Value) -> Result<Value> {
        let op = field(q, "op")?;
        if op != "open" && index(q, "rev")? != self.rev {
            return Err("Stale revision".into());
        }
        let mut cursor = self.cursor;
        let mut saved = self.saved;
        let mut edits = self.edits.clone();
        let changed = match op {
            "edit" | "append" => {
                if cursor >= 1000 {
                    return Err("Save a copy and reopen to continue".into());
                }
                if saved.is_some_and(|s| s > cursor) {
                    saved = None
                }
                edits.truncate(cursor);
                edits.push(q.clone());
                cursor += 1;
                true
            }
            "undo" if cursor > 0 => {
                cursor -= 1;
                true
            }
            "redo" if cursor < edits.len() => {
                cursor += 1;
                true
            }
            "open" | "view" | "save" => false,
            _ => return Err("Command unavailable".into()),
        };
        // Bounded preview: replay against an immutable base, then commit only
        // after computation and recovery succeed. Failed edits are side-effect free.
        let mut model = self.base.clone();
        for cmd in &edits[..cursor] {
            model.edit(cmd)?;
        }
        let mut response = model.view(&q["sheet"])?;
        if response.to_string().len() > MAX - 1024 {
            return Err("View exceeds preview limits".into());
        }
        if changed || op == "save" {
            let data = match (&self.src, cursor) {
                (Some(src), 0) => src.clone(),
                _ => model.export(self.src.as_deref())?,
            };
            if data.len() > MAX {
                return Err("Result exceeds preview size limit".into());
            }
            Model::load(&self.kind, Some(&data))?;
            if op == "save" {
                let path = Path::new(field(q, "path")?);
                if !path
                    .extension()
                    .is_some_and(|ext| ext.eq_ignore_ascii_case(&self.kind))
                {
                    return Err("File extension must match the original format".into());
                }
                write_file(path, &data, false)?;
                saved = Some(cursor);
            } else if saved != Some(cursor) {
                write_file(&self.draft, &data, true)?;
            }
            if saved == Some(cursor) {
                let _ = fs::remove_file(&self.draft);
            }
        }
        self.edits = edits;
        self.saved = saved;
        self.cursor = cursor;
        self.rev += usize::from(changed);
        response["rev"] = json!(self.rev);
        response["dirty"] = json!(self.saved != Some(cursor));
        response["undo"] = json!(cursor > 0);
        response["redo"] = json!(cursor < self.edits.len());
        Ok(response)
    }
}
fn main() -> io::Result<()> {
    let mut input = io::stdin().lock();
    let mut output = io::stdout().lock();
    let mut current: Option<Session> = None;
    let mut header = [0u8; 4];
    while input.read_exact(&mut header).is_ok() {
        let n = u32::from_be_bytes(header) as usize;
        if n > 1 << 20 {
            break;
        }
        let mut buf = vec![0; n];
        input.read_exact(&mut buf)?;
        let req: Value = serde_json::from_slice(&buf)?;
        let result = (|| -> Result<Value> {
            if req["op"] == "open" {
                if current.is_some() {
                    return Err("File already open".into());
                }
                current = Some(Session::open(&req)?);
            }
            current.as_mut().ok_or("Open a file first")?.handle(&req)
        })();
        let mut reply = result.unwrap_or_else(|e| json!({"error":e}));
        reply["id"] = req["id"].clone();
        let bytes = serde_json::to_vec(&reply)?;
        output.write_all(&(bytes.len() as u32).to_be_bytes())?;
        output.write_all(&bytes)?;
        output.flush()?;
    }
    Ok(())
}
