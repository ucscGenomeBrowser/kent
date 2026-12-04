# Convert an RLHub table (an .rda file holding one R data frame, e.g.
# rlsamples.rda or rlregions_table.rda) to a TSV.
# usage: Rscript rlBaseRdaToTsv.R in.rda out.tsv
args <- commandArgs(trailingOnly = TRUE)
env <- new.env()
load(args[1], envir = env)
objs <- ls(env)
if (length(objs) != 1) stop(paste("expected one object in", args[1], "found:", paste(objs, collapse = " ")))
df <- as.data.frame(get(objs[1], envir = env))
write.table(df, args[2], sep = "\t", quote = FALSE, row.names = FALSE, na = "NA")
