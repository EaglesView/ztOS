use crate::{Result, field, index};
use oelxlsx::{
    engine::Calc,
    model::{Cell, SheetState, Workbook},
    refs::parse_range,
};
use serde_json::{Value, json};

fn literal(cell: &Cell) -> String {
    if let Some(f) = &cell.f {
        return format!("={f}");
    }
    match &cell.v {
        Some(Value::String(s)) => {
            if s.starts_with(['=', '\'']) || s.parse::<f64>().is_ok() {
                format!("'{s}")
            } else {
                s.clone()
            }
        }
        Some(v) => v.to_string(),
        None => String::new(),
    }
}

pub fn update(w: &mut Workbook, cmd: &Value) -> Result<()> {
    let sh = w
        .sheets
        .iter_mut()
        .find(|s| s.id == cmd["sheet"] && s.state == SheetState::Visible)
        .ok_or("Unknown sheet")?;
    let (r, c) = (index(cmd, "row")?, index(cmd, "col")?);
    if r >= 1048576 || c >= 16384 {
        return Err("Outside worksheet".into());
    }
    let (r, c) = (r as u32, c as u32);
    let protected = |range: &str| {
        parse_range(range).is_some_and(|a| r >= a.r0 && r <= a.r1 && c >= a.c0 && c <= a.c1)
    };
    if sh.merges.iter().any(|a| protected(a))
        || sh
            .cells
            .iter()
            .any(|x| x.a.as_deref().is_some_and(protected))
    {
        return Err("Merged and array cells are read-only".into());
    }
    let text = field(cmd, "text")?;
    let i = sh.cells.iter().position(|x| x.r == r && x.c == c);
    let mut cell = Cell {
        r,
        c,
        ..Default::default()
    };
    if let Some(i) = i {
        if sh.cells[i].rich.is_some() {
            return Err("Rich text cells are read-only".into());
        }
        cell.s = sh.cells[i].s;
    }
    if let Some(f) = text.strip_prefix('=') {
        if f.trim().is_empty() {
            return Err("Enter a formula after =".into());
        }
        cell.f = Some(f.into());
    } else if !text.is_empty() {
        let n = text.parse::<f64>().ok().filter(|n| {
            n.is_finite() && !(text.starts_with('0') && text.len() > 1 && !text.starts_with("0."))
        });
        if let Some(n) = n {
            cell.t = Some("n".into());
            cell.v = Some(json!(n));
        } else {
            cell.t = Some("s".into());
            cell.v = Some(json!(text.strip_prefix('\'').unwrap_or(text)));
        }
    }
    if let Some(i) = i {
        sh.cells[i] = cell
    } else {
        sh.cells.push(cell)
    }
    Ok(())
}

pub fn recalc(w: &mut Workbook) -> Result<Calc> {
    if w.sheets.iter().map(|s| s.cells.len()).sum::<usize>() > 25000 {
        return Err("This preview supports up to 25,000 populated cells".into());
    }
    let mut calc = Calc::new(w)?;
    // The OEL engine can fall back to text on an unparseable formula.
    // Never persist that fallback or invalidate a cached result without warning.
    for (i, s) in w.sheets.iter().enumerate() {
        for c in s.cells.iter().filter(|c| c.f.is_some()) {
            let val = calc.cell_out(i, c.r, c.c).ok_or("Formula has no result")?;
            if val.text == literal(c)
                || (val.t == "e"
                    && (val.text == "#NAME?" || c.t.as_deref().is_some_and(|t| t != "e")))
            {
                return Err(format!(
                    "Check the formula in {}!{}",
                    s.name,
                    oelxlsx::refs::a1(c.r, c.c)
                ));
            }
        }
    }
    calc.fill_cached(w);
    Ok(calc)
}

pub fn view(w: &Workbook, calc: &Calc, id: &Value) -> Result<Value> {
    let sheets: Vec<_> = w
        .sheets
        .iter()
        .filter(|s| s.state == SheetState::Visible)
        .map(|s| json!([s.id, s.name]))
        .collect();
    let (i, s) = w
        .sheets
        .iter()
        .enumerate()
        .find(|(_, s)| s.state == SheetState::Visible && (id.is_null() || id == &s.id))
        .ok_or("No visible sheet")?;
    let cells: Vec<_> = s
        .cells
        .iter()
        .map(|c| {
            let display = calc
                .cell_out(i, c.r, c.c)
                .map(|x| x.text)
                .unwrap_or_default();
            json!([
                c.r,
                c.c,
                display,
                literal(c),
                c.f.is_some(),
                c.t.as_deref() == Some("n")
            ])
        })
        .collect();
    let hidden: Vec<_> = s
        .cols
        .iter()
        .filter(|c| c.hidden)
        .map(|c| [c.min, c.max])
        .collect();
    let rows: Vec<_> = s.rows.iter().filter(|r| r.hidden).map(|r| r.r).collect();
    Ok(json!({"sheets":sheets,"sheet":s.id,"cells":cells,"hidden":hidden,"rows":rows}))
}
