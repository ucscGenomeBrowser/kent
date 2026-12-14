table taxonomyGeneticCode
"NCBI taxonomy genetic code ids for each taxId, from the taxdump nodes.dmp and merged.dmp files"
    (
    uint taxId primary;  "NCBI taxId, includes the old ids of merged nodes"
    uint newTaxId;       "the same as taxId, or the taxId this old id was merged into"
    ubyte gc;            "nuclear genetic code id (NCBI transl_table)"
    ubyte mgc;           "mitochondrial genetic code id, 0 means none"
    ubyte pgc;           "plastid genetic code id, 0 means not given in this taxdump"
    )
