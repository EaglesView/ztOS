// Editable examples created entirely offline with the same commands as real files.
use crate::{Model, Result};
use serde_json::json;

pub fn fill(model: &mut Model, fr: bool) -> Result<()> {
    match model {
        Model::Book(w) => {
            let sh = w.sheets[0].id.clone();
            w.sheets[0].name = if fr { "Dépenses" } else { "Expenses" }.into();
            let mut rows = if fr {
                vec![
                    ["Poste", "Budget", "Payé", "Solde"],
                    ["Loyer", "Épicerie", "Transport", "Internet"],
                ]
            } else {
                vec![
                    ["Item", "Budget", "Paid", "Balance"],
                    ["Rent", "Groceries", "Transit", "Internet"],
                ]
            };
            let items = rows.pop().unwrap();
            for (r, (b, p)) in [
                ("1450", "1450"),
                ("425", "382"),
                ("120", "95"),
                ("60", "60"),
            ]
            .iter()
            .enumerate()
            {
                rows.push([items[r], b, p, ["=B2-C2", "=B3-C3", "=B4-C4", "=B5-C5"][r]]);
            }
            rows.push(["Total", "=SUM(B2:B5)", "=SUM(C2:C5)", "=SUM(D2:D5)"]);
            for (r, row) in rows.iter().enumerate() {
                for (c, t) in row.iter().enumerate() {
                    model.edit(&json!({"sheet":sh,"row":r,"col":c,"text":t}))?;
                }
            }
        }
        Model::Doc(_) => {
            let paragraphs = if fr {
                [
                    "La Gaspésie en trois jours",
                    "Jour 1 — Sainte-Anne-des-Monts",
                    "Longer le fleuve en voiture et arriver au quai pour le coucher du soleil.",
                    "Jour 2 — Parc Forillon",
                    "Préparer un pique-nique et partir tôt pour le sentier du mont Saint-Alban.",
                    "Jour 3 — Percé",
                    "Prendre le premier bateau pour l’île Bonaventure.",
                ]
            } else {
                [
                    "Three days in Gaspésie",
                    "Day 1 — Sainte-Anne-des-Monts",
                    "Follow the river east and reach the wharf in time for sunset.",
                    "Day 2 — Forillon National Park",
                    "Pack lunch and leave early for the Mont-Saint-Alban trail.",
                    "Day 3 — Percé",
                    "Take the first boat to Bonaventure Island.",
                ]
            };
            for (i, t) in paragraphs.iter().enumerate() {
                model.edit(&json!({"op":if i==0{"edit"}else{"append"},"block":0,"text":t}))?;
            }
        }
        Model::Deck(_) => {
            let slides = if fr {
                [
                    ["Atelier photo", "La lumière naturelle"],
                    ["Le matin", "Chercher les ombres longues."],
                    ["Le soir", "Photographier les silhouettes."],
                ]
            } else {
                [
                    ["Photo workshop", "Working with natural light"],
                    ["Morning", "Look for long shadows."],
                    ["Evening", "Frame a silhouette against the sky."],
                ]
            };
            for (i, pair) in slides.iter().enumerate() {
                if i != 0 {
                    model.edit(&json!({"op":"append","slide":0}))?;
                }
                for (j, t) in pair.iter().enumerate() {
                    model.edit(&json!({"slide":i,"shape":j,"text":t}))?;
                }
            }
        }
    }
    Ok(())
}
