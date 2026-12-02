//! Every button the phone can press. Only these actions can ever be run.
//!
//! `Cmd(id)` calls SolidWorks' own `ISldWorks::RunCommand` with an id from
//! `swCommands_e` (read from SolidWorks.Interop.swcommands.dll), so it works
//! without any keyboard shortcuts being set up. `Keys` sends a key chord to the
//! SolidWorks window, using SolidWorks' default shortcuts.

pub enum Kind {
    Cmd(i32),
    Keys(&'static [u16]),
    /// A sketch relation added to the current selection with `ModelDoc2::SketchAddConstraints`.
    /// Several names are tried in order (e.g. lines vs. points need different ones).
    Relation(&'static [&'static str]),
}

pub struct Action {
    pub id: &'static str,
    pub label: &'static str,
    pub group: &'static str,
    pub icon: &'static str,
    pub kind: Kind,
}

// Virtual-key codes
const CTRL: u16 = 0x11;
const SHIFT: u16 = 0x10;
const ESC: u16 = 0x1B;
const ENTER: u16 = 0x0D;
const DEL: u16 = 0x2E;
const SPACE: u16 = 0x20;
const fn k(c: char) -> u16 {
    c as u16 // 'A'..'Z' and '0'..'9' match their virtual-key codes
}

macro_rules! cmd {
    ($id:literal, $label:literal, $group:literal, $icon:literal, $n:expr) => {
        Action { id: $id, label: $label, group: $group, icon: $icon, kind: Kind::Cmd($n) }
    };
}
macro_rules! rel {
    ($id:literal, $label:literal, $icon:literal, [$($n:literal),+]) => {
        Action { id: $id, label: $label, group: "@relation", icon: $icon, kind: Kind::Relation(&[$($n),+]) }
    };
}
macro_rules! keys {
    ($id:literal, $label:literal, $group:literal, $icon:literal, [$($k:expr),+]) => {
        Action { id: $id, label: $label, group: $group, icon: $icon, kind: Kind::Keys(&[$($k),+]) }
    };
}

pub static ACTIONS: &[Action] = &[
    // ── Features ──────────────────────────────────────────────
    cmd!("fsketch", "Sketch", "Features", "✎", 45),
    cmd!("extrude", "Extrude", "Features", "⬆", 8),
    cmd!("cut", "Ext. Cut", "Features", "⬇", 10),
    cmd!("revolve", "Revolve", "Features", "↻", 24),
    cmd!("rcut", "Rev. Cut", "Features", "↺", 48),
    cmd!("fillet", "Fillet", "Features", "◜", 9),
    cmd!("chamfer", "Chamfer", "Features", "◸", 11),
    cmd!("shell", "Shell", "Features", "▢", 32),
    cmd!("hole", "Hole Wizard", "Features", "◎", 39),
    cmd!("rib", "Rib", "Features", "┃", 125),
    cmd!("draft", "Draft", "Features", "⟋", 40),
    cmd!("sweep", "Sweep", "Features", "〰", 64),
    cmd!("loft", "Loft", "Features", "⧖", 25),
    cmd!("lpattern", "Linear Pattern", "Features", "⋯", 18),
    cmd!("cpattern", "Circ. Pattern", "Features", "⟳", 73),
    cmd!("mirror", "Mirror", "Features", "⇋", 83),
    cmd!("plane", "Ref. Plane", "Features", "▱", 23),
    cmd!("measure", "Measure", "Features", "📏", 92),
    cmd!("mass", "Mass Props", "Features", "⚖", 343),
    // ── Sheet Metal ───────────────────────────────────────────
    cmd!("smsketch", "Sketch", "Sheet Metal", "✎", 45),
    cmd!("smbase", "Base Flange", "Sheet Metal", "▬", 320),
    cmd!("smedge", "Edge Flange", "Sheet Metal", "⌐", 359),
    cmd!("smmiter", "Miter Flange", "Sheet Metal", "⌜", 324),
    cmd!("smhem", "Hem", "Sheet Metal", "⊃", 363),
    cmd!("smjog", "Jog", "Sheet Metal", "⎍", 372),
    cmd!("smsketchbend", "Sketched Bend", "Sheet Metal", "∠", 323),
    cmd!("smcut", "Ext. Cut", "Sheet Metal", "⬇", 10),
    cmd!("smflatten", "Flatten", "Sheet Metal", "▭", 138),
    cmd!("smunfold", "Unfold", "Sheet Metal", "⇲", 326),
    cmd!("smfold", "Fold", "Sheet Metal", "⇱", 325),
    cmd!("smclosedcorner", "Closed Corner", "Sheet Metal", "◳", 360),
    cmd!("smbreakcorner", "Break Corner", "Sheet Metal", "◺", 364),
    cmd!("smrelief", "Corner Relief", "Sheet Metal", "◲", 3112),
    cmd!("smgusset", "SM Gusset", "Sheet Metal", "◣", 3111),
    cmd!("smrip", "Rip", "Sheet Metal", "⫽", 297),
    cmd!("smtabslot", "Tab & Slot", "Sheet Metal", "⊓", 3234),
    cmd!("smform", "Forming Tool", "Sheet Metal", "◍", 560),
    cmd!("smlofted", "Lofted Bend", "Sheet Metal", "⧖", 406),
    cmd!("smswept", "Swept Flange", "Sheet Metal", "〰", 3041),
    cmd!("smconvert", "Convert to SM", "Sheet Metal", "⇄", 2245),
    cmd!("sminsertbends", "Insert Bends", "Sheet Metal", "⌙", 118),
    cmd!("smnobends", "No Bends", "Sheet Metal", "⊟", 139),
    // ── Weldments ─────────────────────────────────────────────
    cmd!("wsketch", "Sketch", "Weldments", "✎", 45),
    cmd!("w3dsketch", "3D Sketch", "Weldments", "✎", 89),
    cmd!("weldment", "Weldment", "Weldments", "⌗", 450),
    cmd!("wstruct", "Struct. Member", "Weldments", "⌶", 465),
    cmd!("wadvstruct", "Adv. Structure", "Weldments", "⌶", 3335),
    cmd!("wtrim", "Trim/Extend", "Weldments", "✂", 466),
    cmd!("wboss", "Extrude", "Weldments", "⬆", 8),
    cmd!("wcut", "Ext. Cut", "Weldments", "⬇", 10),
    cmd!("whole", "Hole Wizard", "Weldments", "◎", 39),
    cmd!("wgusset", "Gusset", "Weldments", "◣", 453),
    cmd!("wendcap", "End Cap", "Weldments", "▣", 570),
    cmd!("wbead", "Weld Bead", "Weldments", "⌒", 2796),
    cmd!("wcutlist", "Update Cut List", "Weldments", "☰", 2602),
    // ── Sketch ────────────────────────────────────────────────
    cmd!("sketch", "Sketch", "Sketch", "✎", 45),
    cmd!("exitsketch", "Exit Sketch", "Sketch", "✔", 862),
    // Also pops up by itself when you select several things in a sketch.
    cmd!("relation", "Relations", "Sketch", "⊥", 71),
    // Tools with types (like SolidWorks' flyouts): the tile runs the type you used last,
    // and the phone shows the types as a strip. Types live in group "@<tile id>".
    cmd!("line", "Line", "Sketch", "╱", 43),
    cmd!("rect", "Rectangle", "Sketch", "▭", 79),
    cmd!("circle", "Circle", "Sketch", "○", 46),
    cmd!("arc", "Arc", "Sketch", "◠", 44),
    cmd!("slot", "Slot", "Sketch", "⊂⊃", 2864),
    cmd!("spline", "Spline", "Sketch", "∿", 47),
    cmd!("ellipse", "Ellipse", "Sketch", "⬭", 87),
    cmd!("polygon", "Polygon", "Sketch", "⬡", 305),
    cmd!("point", "Point", "Sketch", "•", 72),
    cmd!("dim", "Smart Dim", "Sketch", "↔", 38),
    cmd!("trim", "Trim", "Sketch", "✂", 59),
    cmd!("offset", "Offset", "Sketch", "⧉", 76),
    cmd!("convert", "Convert", "Sketch", "⇲", 57),
    cmd!("skmirror", "Mirror Ent.", "Sketch", "⇋", 61),
    cmd!("skfillet", "Fillet/Chamfer", "Sketch", "◜", 62),
    cmd!("sklpattern", "Sk. Pattern", "Sketch", "⋯", 172),
    cmd!("fulldef", "Fully Define", "Sketch", "🔒", 600),
    // ── Tool types (shown as a strip when their tile is tapped) ──
    cmd!("line_line", "Line", "@line", "╱", 43),
    cmd!("line_center", "Centerline", "@line", "┄", 49),
    cmd!("line_mid", "Midpoint Line", "@line", "⟋", 3118),
    cmd!("rect_corner", "Corner", "@rect", "▭", 79),
    cmd!("rect_center", "Center", "@rect", "⊡", 2794),
    cmd!("rect_3pt", "3 Point Corner", "@rect", "◇", 2793),
    cmd!("rect_3ptc", "3 Point Center", "@rect", "◈", 2795),
    cmd!("rect_para", "Parallelogram", "@rect", "▱", 294),
    cmd!("circle_ctr", "Circle", "@circle", "○", 46),
    cmd!("circle_per", "Perimeter", "@circle", "◯", 545),
    cmd!("arc_ctr", "Centerpoint", "@arc", "◜", 44),
    cmd!("arc_tan", "Tangent", "@arc", "⌒", 69),
    cmd!("arc_3pt", "3 Point", "@arc", "◠", 80),
    cmd!("slot_straight", "Straight", "@slot", "⊂⊃", 2864),
    cmd!("slot_ctrstraight", "Center Straight", "@slot", "⊂•⊃", 2865),
    cmd!("slot_3ptarc", "3 Point Arc", "@slot", "◠", 2866),
    cmd!("slot_ctrarc", "Center Arc", "@slot", "◜", 2867),
    cmd!("spline_spline", "Spline", "@spline", "∿", 47),
    cmd!("spline_style", "Style Spline", "@spline", "⌇", 3099),
    cmd!("ell_ellipse", "Ellipse", "@ellipse", "⬭", 87),
    cmd!("ell_partial", "Partial", "@ellipse", "◖", 86),
    cmd!("ell_parabola", "Parabola", "@ellipse", "∩", 151),
    cmd!("ell_conic", "Conic", "@ellipse", "⌒", 3049),
    cmd!("skf_fillet", "Sketch Fillet", "@skfillet", "◜", 62),
    cmd!("skf_chamfer", "Sketch Chamfer", "@skfillet", "◸", 358),
    // Sketch relations, added to what is selected now (select with the mouse, using Multi
    // for several) through the API. Names are SolidWorks' constraint ids ("sg...").
    rel!("rel_coinc", "Coincident", "⊙", ["sgCOINCIDENT", "sgMERGEPOINTS"]),
    rel!("rel_horiz", "Horizontal", "—", ["sgHORIZONTAL2D", "sgHORIZONTALPOINTS2D"]),
    rel!("rel_vert", "Vertical", "|", ["sgVERTICAL2D", "sgVERTICALPOINTS2D"]),
    rel!("rel_mid", "Midpoint", "⋯", ["sgATMIDDLE"]),
    rel!("rel_colin", "Collinear", "⟋", ["sgCOLINEAR"]),
    rel!("rel_perp", "Perpendicular", "⊥", ["sgPERPENDICULAR"]),
    rel!("rel_para", "Parallel", "∥", ["sgPARALLEL"]),
    rel!("rel_tan", "Tangent", "◠", ["sgTANGENT"]),
    rel!("rel_conc", "Concentric", "◎", ["sgCONCENTRIC"]),
    rel!("rel_corad", "Coradial", "◌", ["sgCORADIAL"]),
    rel!("rel_equal", "Equal", "=", ["sgSAMELENGTH", "sgSAMERADIUS"]),
    rel!("rel_sym", "Symmetric", "⧄", ["sgSYMMETRIC"]),
    rel!("rel_fix", "Fix", "⚓", ["sgFIXED"]),
    cmd!("rel_add", "Add Relation…", "@relation", "⊥", 71),
    cmd!("rel_show", "Show/Delete", "@relation", "👁", 60),
    // ── View ──────────────────────────────────────────────────
    keys!("front", "Front", "View", "F", [CTRL, k('1')]),
    keys!("back", "Back", "View", "B", [CTRL, k('2')]),
    keys!("left", "Left", "View", "L", [CTRL, k('3')]),
    keys!("right", "Right", "View", "R", [CTRL, k('4')]),
    keys!("top", "Top", "View", "T", [CTRL, k('5')]),
    keys!("bottom", "Bottom", "View", "Bo", [CTRL, k('6')]),
    keys!("iso", "Isometric", "View", "◇", [CTRL, k('7')]),
    keys!("normal", "Normal To", "View", "⊙", [CTRL, k('8')]),
    keys!("fit", "Zoom Fit", "View", "⛶", [k('F')]),
    keys!("zin", "Zoom In", "View", "＋", [SHIFT, k('Z')]),
    keys!("zout", "Zoom Out", "View", "－", [k('Z')]),
    keys!("viewsel", "View Cube", "View", "⬚", [SPACE]),
    cmd!("section", "Section View", "View", "◧", 124),
    keys!("redraw", "Redraw", "View", "⟲", [CTRL, k('R')]),
    // ── Assembly ── / ── Drawing ──
    cmd!("insertcomp", "Insert Comp.", "Assembly", "⊕", 13),
    cmd!("mate", "Mate", "Assembly", "🔗", 90),
    cmd!("explode", "Exploded View", "Assembly", "💥", 135),
    cmd!("makedrw", "Make Drawing", "Assembly", "📄", 461),
    cmd!("std3", "Std 3 View", "Drawing", "▦", 42),
    cmd!("modelview", "Model View", "Drawing", "▣", 77),
    cmd!("projview", "Projected", "Drawing", "⇥", 28),
    cmd!("drwsection", "Drw Section", "Drawing", "◩", 34),
    cmd!("bom", "BOM", "Drawing", "☰", 88),
    cmd!("drwdim", "Smart Dim", "Drawing", "↔", 38),
    cmd!("drwmeasure", "Measure", "Assembly", "📏", 92),
    // ── Edit (always-visible bar) ─────────────────────────────
    keys!("undo", "Undo", "Edit", "↶", [CTRL, k('Z')]),
    keys!("redo", "Redo", "Edit", "↷", [CTRL, k('Y')]),
    keys!("rebuild", "Rebuild", "Edit", "⟳", [CTRL, k('B')]),
    keys!("open", "Open", "Edit", "📂", [CTRL, k('O')]),
    keys!("save", "Save", "Edit", "💾", [CTRL, k('S')]),
    keys!("ok", "OK / Enter", "Edit", "✔", [ENTER]),
    keys!("esc", "Esc", "Edit", "✕", [ESC]),
    keys!("delete", "Delete", "Edit", "⌫", [DEL]),
];

pub fn find(id: &str) -> Option<&'static Action> {
    ACTIONS.iter().find(|a| a.id == id)
}

/// The list the page renders, as JSON (built by hand to avoid a serde dependency).
/// Tiles that keep their place at the top of their tab, whatever the usage.
const PINNED: &[&str] = &["fsketch", "smsketch", "sketch", "exitsketch"];

/// The tile a press counts for: a type ("rect_center", group "@rect") counts for its tool.
pub fn usage_key(a: &Action) -> &'static str {
    a.group.strip_prefix('@').unwrap_or(a.id)
}

/// The button list for the pad, each tab ordered by how much it is used (`score` per tile
/// id, higher first). Pinned tiles stay first; the bottom bar ("Edit") and the type strips
/// ("@...") keep their fixed order; ties keep the original order.
pub fn to_json(score: &dyn Fn(&str) -> f64) -> String {
    let mut order: Vec<usize> = (0..ACTIONS.len()).collect();
    // Stable sort: only tiles of the same reorderable group move relative to each other.
    let group_rank = |g: &str| ACTIONS.iter().position(|a| a.group == g).unwrap_or(0);
    order.sort_by(|&i, &j| {
        let (a, b) = (&ACTIONS[i], &ACTIONS[j]);
        let (ga, gb) = (group_rank(a.group), group_rank(b.group));
        if ga != gb {
            return ga.cmp(&gb).then(i.cmp(&j));
        }
        if a.group == "Edit" || a.group.starts_with('@') {
            return i.cmp(&j);
        }
        let (pa, pb) = (PINNED.contains(&a.id), PINNED.contains(&b.id));
        if pa != pb {
            return pb.cmp(&pa); // pinned first
        }
        if pa {
            return i.cmp(&j);
        }
        score(b.id).partial_cmp(&score(a.id)).unwrap_or(std::cmp::Ordering::Equal).then(i.cmp(&j))
    });
    let esc = |s: &str| s.replace('\\', "\\\\").replace('"', "\\\"");
    let items: Vec<String> = order
        .iter()
        .map(|&i| &ACTIONS[i])
        .map(|a| {
            format!(
                r#"{{"id":"{}","label":"{}","group":"{}","icon":"{}"}}"#,
                esc(a.id),
                esc(a.label),
                esc(a.group),
                esc(a.icon)
            )
        })
        .collect();
    format!("[{}]", items.join(","))
}
