use crate::{Result, field, index};
use oelpptx::{Deck, model::Run};
use serde_json::{Value, json};

fn paragraph(s: &str) -> Value {
    if s.is_empty() {
        return json!({"type":"paragraph","content":[]});
    }
    json!({"type":"paragraph","content":[{"type":"text","text":s}]})
}

fn collect(node: &Value, out: &mut String) {
    if let Some(t) = node["text"].as_str() {
        out.push_str(t)
    }
    if let Some(nodes) = node["content"].as_array() {
        for n in nodes {
            collect(n, out);
            if n["type"] == "paragraph" {
                out.push('\n')
            }
        }
    }
}

fn simple(block: &Value) -> bool {
    block["type"] == "paragraph"
        && block["content"]
            .as_array()
            .is_none_or(|v| v.is_empty() || (v.len() == 1 && v[0]["type"] == "text"))
}

pub fn doc_view(doc: &Value) -> Result<Value> {
    let mut rows = Vec::new();
    if doc["doc"]["content"]
        .as_array()
        .is_some_and(|v| v.len() > 2000)
    {
        return Err("More than 2,000 document blocks".into());
    }
    for b in doc["doc"]["content"]
        .as_array()
        .ok_or("Missing document body")?
    {
        let mut text = String::new();
        collect(b, &mut text);
        rows.push(json!([text, simple(b), b["attrs"]["styleId"]]));
    }
    Ok(json!({"blocks":rows}))
}

pub fn edit_doc(doc: &mut Value, cmd: &Value) -> Result<()> {
    let blocks = doc["doc"]["content"].as_array_mut().ok_or("Missing body")?;
    // A single confirmation can change several paragraphs. Process in reverse
    // document order so a split cannot shift any pending source block index.
    let changes = match cmd.get("paragraphs") {
        Some(v) => v.as_array().ok_or("Expected paragraph edits")?.as_slice(),
        None => std::slice::from_ref(cmd),
    };
    let mut upper = blocks.len() + 1;
    for change in changes.iter().rev() {
        let i = if change["op"] == "append" {
            blocks.len()
        } else {
            index(change, "block")?
        };
        if i >= upper || i > blocks.len() {
            return Err("Invalid paragraph order".into());
        }
        upper = i;
        let text = field(change, "text")?;
        if text.chars().count() > 32000 || text.chars().any(|c| c.is_control() && c != '\n') {
            return Err("Use at most 32,000 characters and no control characters".into());
        }
        let mut lines = text.split('\n');
        let first = lines.next().unwrap_or("");
        if change["op"] == "append" {
            blocks.push(paragraph(first));
        } else {
            let b = blocks.get_mut(i).ok_or("No paragraph")?;
            if !simple(b) {
                return Err("Mixed formatting is read-only".into());
            }
            if first.is_empty() {
                b["content"] = json!([])
            } else if b["content"][0].is_null() {
                b["content"] = paragraph(first)["content"].take()
            } else {
                b["content"][0]["text"] = json!(first)
            }
        }
        blocks.splice(i + 1..i + 1, lines.map(paragraph));
        if blocks.len() > 2000 {
            return Err("More than 2,000 document blocks".into());
        }
    }
    Ok(())
}

pub fn slide_view(deck: &Deck) -> Value {
    let slides: Vec<_> = deck
        .slides
        .iter()
        .map(|slide| {
            slide
                .elements
                .iter()
                .enumerate()
                .filter_map(|(i, e)| {
                    let body = e.text.as_ref()?;
                    let p = body.paras.first()?;
                    let editable = body.paras.len() == 1
                        && (p.runs.is_empty() || (p.runs.len() == 1 && p.runs[0].kind == "text"));
                    let text = body
                        .paras
                        .iter()
                        .map(|para| {
                            para.runs
                                .iter()
                                .map(|r| r.text.as_str())
                                .collect::<String>()
                        })
                        .collect::<Vec<_>>()
                        .join("\n");
                    let run = p.runs.first().map(|r| &r.props);
                    let level = body.levels.get(p.lvl as usize);
                    let size = run
                        .and_then(|r| r.size)
                        .or_else(|| level.map(|l| l.size))
                        .unwrap_or(24.);
                    let bold = run
                        .and_then(|r| r.bold)
                        .or_else(|| level.map(|l| l.bold))
                        .unwrap_or(false);
                    let align = p
                        .props
                        .align
                        .as_deref()
                        .or_else(|| level.map(|l| l.align.as_str()))
                        .unwrap_or("l");
                    Some(json!([
                        i,
                        text,
                        editable,
                        e.name,
                        [e.x, e.y, e.cx, e.cy, size, bold, align, body.body.anchor]
                    ]))
                })
                .collect::<Vec<Value>>()
        })
        .collect();
    json!({"slides":slides,"size":[deck.width,deck.height]})
}

pub fn edit_slide(deck: &mut Deck, cmd: &Value) -> Result<()> {
    if cmd["op"] == "append" {
        let mut slide = deck
            .slides
            .get(index(cmd, "slide")?)
            .ok_or("No slide")?
            .clone();
        slide.id = format!("ztoffice-copy-{}", deck.slides.len());
        deck.slides.push(slide);
        return Ok(());
    }
    let body = deck
        .slides
        .get_mut(index(cmd, "slide")?)
        .ok_or("No slide")?
        .elements
        .get_mut(index(cmd, "shape")?)
        .and_then(|e| e.text.as_mut())
        .ok_or("No text box")?;
    if body.paras.len() != 1 {
        return Err("Complex text box".into());
    }
    let runs = &mut body.paras[0].runs;
    if runs.is_empty() {
        runs.push(Run {
            kind: "text".into(),
            ..Default::default()
        });
    }
    if runs.len() != 1 || runs[0].kind != "text" {
        return Err("Mixed formatting is read-only".into());
    }
    runs[0].text = field(cmd, "text")?.into();
    Ok(())
}
