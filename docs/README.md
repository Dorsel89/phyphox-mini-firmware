# Dokumentation bauen

Die Dokumentation besteht aus zwei Teilen: den Seiten (MkDocs Material) und der API-Referenz aus den
Code-Kommentaren (Doxygen). Sie wird in **zwei Schritten** gebaut, weil `mkdocs build` den Ordner `site/`
zuerst leert und Doxygen danach nach `site/api/` schreibt.

## Lokal bauen

Im Wurzelordner des Repositories:

```bash
pip install -r docs/requirements.txt
python tools/gen_ble_docs.py          # erzeugt docs/ble-schnittstelle.md aus phyfob-interface.yaml
mkdocs build --strict                 # Seiten nach site/
(cd docs && doxygen Doxyfile)         # API-Referenz nach site/api/ (Doxygen muss installiert sein)
```

Doxygen muss **im Ordner `docs/`** laufen, weil die Pfade im [Doxyfile](Doxyfile) relativ dazu stehen
(`../app/src`). Ein Aufruf `doxygen docs/Doxyfile` aus dem Wurzelordner findet die Quellen nicht.

Zum Ansehen beim Schreiben: `mkdocs serve` (die API-Referenz fehlt dann).

## Was erzeugt wird

- `docs/ble-schnittstelle.md` wird **nicht von Hand** bearbeitet. Es entsteht aus `phyfob-interface.yaml`.
  `python tools/gen_ble_docs.py --check` beendet sich mit Exit-Code 1, wenn die Datei veraltet ist (für CI).
- Links auf Dateien außerhalb von `docs/` (zum Beispiel `../app/src/main.c`) funktionieren beim Lesen auf GitHub direkt.
  Beim Bau schreibt der Hook `tools/mkdocs_hooks.py` sie in GitHub-URLs um (Einstellung `extra.repo_ref` in `mkdocs.yml`).

## Veröffentlichen

Die Veröffentlichung auf GitHub Pages geschieht in der CI, nicht von Hand.

Zuständig ist der Job `deploy-docs` in [.github/workflows/ci.yml](../.github/workflows/ci.yml). Er veröffentlicht
bei jedem Push auf `main`. In den Einstellungen des Repositories muss dafür unter **Settings → Pages** als Quelle
„GitHub Actions“ gewählt sein.
