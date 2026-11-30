table mrcHollandProbes
"MRC Holland MLPA, digitalMLPA and SALSA Melt Assay probes, bed9+2"
    (
    string chrom;      "Chromosome"
    uint   chromStart; "Start position of the probe target"
    uint   chromEnd;   "End position of the probe target"
    string name;       "Probe ID|Product code and probe identifier"
    uint   score;      "Not used, always 100"
    char[1] strand;    "Strand"
    uint   thickStart; "Same as chromStart"
    uint   thickEnd;   "Same as chromEnd"
    uint   reserved;   "Color, one shade per product"
    string product;    "Product|Product code, version and name"
    string productUrl; "Product page"
    )
