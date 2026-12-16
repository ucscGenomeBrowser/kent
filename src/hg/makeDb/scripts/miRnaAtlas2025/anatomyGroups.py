"""Anatomical grouping of miRNATissueAtlas 2025 tissues (Biotype tissue), decided 2026-11-02.

Replaces the atlas Organ_system column. Keys are (atlas Organ_system, Tissue) because some
tissue names occur under two organ systems (cortex, lymphocyte, bronchus, limb_muscle,
pericardium). Value None = drop the sample from the tissue tracks.
"""

# group -> list of (Organ_system, Tissue); '*' = all tissues of that atlas organ system
GROUPS = {
    "body fluids, microbiome-rich": [("feces", "*"), ("saliva", "*"), ("sweat", "*"),
                                     ("lung", "lavage"), ("milk", "*")],
    "body fluids, low biomass": [("spinal_cord", "csf"), ("aqueous_humor", "*"), ("tears", "*")],
    "urine": [("urine", "*")],
    "blood": [("blood", "*")],
    "blood vessels": [("artery", "*"), ("vein", "*"), ("umbilical_cord", "huvec")],
    "immune cells and lymphoid organs": [("immune_system", "*"), ("lymph_node", "*"), ("blood", "PBMC"),
                                         ("spleen", "*"), ("tonsil", "*")],
    "bone marrow": [("bone_marrow", "*")],
    "skin": [("skin", "*")],
    "eye": [("cornea", "*"), ("retina", "*"), ("sclera", "*")],
    "muscle": [("limb_muscle", "*"), ("heart", "limb_muscle"), ("diaphragm", "*"),
               ("smooth_muscle", "*")],
    "heart": [("heart", "heart"), ("heart", "atrium"), ("heart", "atrial_appendage"),
              ("heart", "ventricle"), ("heart", "pericardium"), ("pericardium", "*")],
    "nervous system": [("brain", "*"), ("spinal_cord", "spinal_cord"), ("nerve", "*")],
    "bone and connective tissue": [("bone", "*"), ("connective_tissue", "*"),
                                   ("spinal_cord", "nucleus_pulposus")],
    "lung and airways": [("airway", "*"), ("trachea", "*"), ("bronchus", "*"), ("lung", "lung"),
                         ("lung", "bronchus"), ("lung", "NSCLC"), ("pleurae", "*")],
    "oral cavity": [("oral_cavity", "*"), ("tongue", "*")],
    "salivary glands": [("salivary_glands", "*"), ("submandibular_gland", "*")],
    "GI tract": [("esophagus", "*"), ("stomach", "*"), ("bowel", "*")],
    "liver and gallbladder": [("liver", "*"), ("gallbladder", "*")],
    "pancreas": [("pancreas", "*")],
    "kidney and urinary tract": [("kidney", "kidney"), ("kidney", "ccRCC"), ("kidney", "cortex"),
                                 ("bladder", "*"), ("urethra", "*")],
    "female reproductive": [("ovary", "*"), ("uterus", "*"), ("cervix", "*"),
                            ("vaginal_tissue", "*")],
    "male reproductive": [("testis", "*"), ("prostate", "*")],
    "breast": [("glandular_breast_tissue", "*")],
    "placenta and umbilical cord": [("placenta", "*"), ("umbilical_cord", "umbilical_cord")],
    "adipose": [("adipose", "*")],
    "adrenal gland": [("adrenal_gland", "*")],
    "thyroid": [("thyroid", "*")],
    "stem cells": [("stem_cells", "*"), ("immune_system", "H9")],
}
DROP = [("kidney", "HEK293")]   # cell line, 565 samples in the cell-line set

# Sub row names more precise than the atlas Tissue label, (Organ_system, Tissue) -> name.
# pharynx: all samples are nasopharynx (NPC biopsies, nasopharyngeal mucosa, NPC lines; 2026-12-15);
# UBERON nasopharynx (UBERON:0001728) is part of the upper respiratory tract, generic pharynx is not.
# cortex: the atlas Tissue "cortex" occurs under brain and under kidney; named by their UBERON terms
# so the two sub rows can be told apart (2026-12-16, QA #34891)
SUB_LABEL = {("airway", "pharynx"): "nasopharynx",
             ("brain", "cortex"): "cerebral cortex",       # UBERON:0000956
             ("kidney", "cortex"): "renal cortex",         # UBERON:0001225
             # atlas words as readers know them (2026-12-16)
             ("brain", "dura_matter"): "dura mater", ("spinal_cord", "csf"): "cerebrospinal fluid",
             ("immune_system", "cd4"): "CD4+ T cells", ("immune_system", "cd19"): "CD19+ B cells",
             ("immune_system", "cd34"): "CD34+ cells"}

# Heatmap row order (decided 2026-11-02): related groups next to each other
ORDER = [
    # nervous and sensory
    "nervous system", "body fluids, low biomass", "eye",
    # endocrine
    "thyroid", "adrenal gland",
    # cardiovascular
    "heart", "blood vessels",
    # blood and immune
    "blood", "bone marrow", "immune cells and lymphoid organs",
    # respiratory
    "lung and airways",
    # digestive
    "oral cavity", "salivary glands", "body fluids, microbiome-rich", "GI tract",
    "liver and gallbladder", "pancreas",
    # urinary
    "kidney and urinary tract", "urine",
    # reproductive
    "male reproductive", "female reproductive", "placenta and umbilical cord", "breast",
    # musculoskeletal and skin
    "muscle", "bone and connective tissue", "adipose", "skin",
    # development
    "stem cells",
]

# Per-study corrections of atlas tissue labels, from ENA/BioSample metadata and marker miRNAs
# (e.g. PRJNA752352: postmortem brain samples labelled heart, liver and blood).
# (study, atlas Tissue) -> group, or None to drop.
# status: agreed = decided by the track curator; proposed = not yet decided (not applied)
# 3rd element: sub row name, by the specimen (2026-12-16; the default "<tissue> relabelled (<study>)"
# showed readers the wrong organ and an accession)
CORRECTIONS = {
    ("PRJNA339130", "kidney"): ("blood", "agreed", "serum (renal cell carcinoma)"),    # serum of kidney patients
    ("PRJNA755276", "kidney"): ("blood", "agreed", "serum (Covid-19)"),    # serum, Covid-19
    ("PRJNA476126", "kidney"): ("blood", "agreed", "blood cells (kidney transplant)"),    # whole blood, transplant rejection
    ("PRJNA527210", "kidney"): ("urine", "agreed", "urine (kidney transplant)"),    # urine, CTOT04
    ("PRJNA527211", "kidney"): ("urine", "agreed", "urine (kidney transplant)"),
    ("PRJNA752352", "heart"): ("nervous system", "agreed", "postmortem brain"),   # postmortem brain regions
    ("PRJNA752352", "liver"): ("nervous system", "agreed", "postmortem brain"),
    ("PRJNA752352", "blood"): ("nervous system", "agreed", "postmortem brain"),
    # PRJNA30709 (ENCODE, 251 runs all labelled adrenal gland): per sample in tissueSampleMoves.tsv
    # (tissues by their BioSample tissue, cell lines and cultured cells dropped), 2026-12-16
    ("PRJNA834668", "skin"): ("blood", "agreed", "plasma (melanoma)"),                  # plasma
    ("PRJNA428991", "liver"): ("immune cells and lymphoid organs", "agreed", "monocytes"),   # monocytes
    ("PRJNA393854", "salivary_glands"): ("skin", "agreed", "cutaneous squamous cell carcinoma"),        # skin SCC
    ("PRJNA931358", "sperm"): ("urine", "agreed", "urine (azoospermia)"),
    ("PRJNA564073", "artery"): ("heart", "agreed", "atrium"),                # atrial tissue
    ("PRJNA433102", "H9"): ("male reproductive", "agreed", "sperm"),  # SRR8543910 "H-GQE sperm 9", not hESC
}


def groupOf(organSystem, tissue):
    """Return the anatomical group of an atlas (Organ_system, Tissue), None to drop it.
    Exact (system, tissue) pairs win over (system, '*')."""
    if (organSystem, tissue) in DROP:
        return None
    exact = [g for g, members in GROUPS.items() if (organSystem, tissue) in members]
    if exact:
        return exact[0]
    star = [g for g, members in GROUPS.items() if (organSystem, "*") in members]
    if star:
        return star[0]
    raise KeyError(f"no group for {organSystem}/{tissue}")
