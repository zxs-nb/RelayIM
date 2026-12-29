"""Check task identifiers, relative Markdown links, and progress structure."""
import re
from pathlib import Path
def markdown_links(text):
    body = re.sub(r"(`{3,}).*?\1|(?<!`)(`+)(?!`)[^\n]*?(?<!`)\2(?!`)", "", text, flags=re.S)
    return [link for link in re.findall(r"\]\(([^)]+)\)", body)
            if not link.startswith(("http:", "https:", "#", "mailto:"))]

def main():
    root=Path(__file__).resolve().parents[1]
    cards=[f"M{i:02}" for i in range(12)]
    def check(condition,message):
        if not condition:
            raise SystemExit(message)
    for k in cards:
        text=(root/f"docs/modules/{k}.md").read_text()
        for x in "ABC":
            check(text.count(k+"-"+x)==1,k+" missing case "+x)
    status=(root/"tracking/status.md").read_text()
    rows=re.findall(r"^\|(M\d\d)\|([A-Z]+)\|",status,re.M)
    check([k for k,s in rows]==cards,"incomplete rows")
    check(all(v in "WAIT READY BUILDING REVIEW REWORK VERIFY DONE BLOCKED".split() for _,v in rows),"unknown phase")
    check(sum(s not in ["DONE","WAIT"] for k,s in rows)<=1,"multiple active modules")
    paths=[root/"README.md",root/"AGENTS.md"]
    for folder in ("docs","contracts","tracking","prompts"):
        paths.extend((root/folder).rglob("*.md"))
    for p in paths:
        for link in markdown_links(p.read_text()):
            check((p.parent/link.split("#")[0]).exists(),str(p)+" missing "+link)
    print("PASS: 12 cards, 36 cases, progress and links in",len(paths),"Markdown files")

if __name__=="__main__":
    main()
