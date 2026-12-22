#!/usr/bin/env bash
#  — le Champ Agenda expose, comme le Calendrier, une propriete
# declarative `Style` TYPEE dans `owl --vscode-data` (entree dsl_properties
# kind=Agenda, name=Style, type=object, object_type=styleAgenda). C'est la
# metadonnee que le designer visuel consomme pour brancher le panneau Style
# de l'Agenda. Le runtime `AGD..Style` marchait deja ; ce test verrouille la
# SURFACE declarative (parite de forme avec le Calendrier).
data=$(cat)

entry=$(printf '%s' "$data" | grep -oE '\{"kind":"Agenda","name":"Style",[^}]*\}' | head -1)
if [ -z "$entry" ]; then
    echo "Agenda.Style: ABSENT"
else
    tp=$(printf '%s' "$entry" | grep -oE '"type":"[^"]*"' | head -1 | sed 's/.*:"//; s/"$//')
    ot=$(printf '%s' "$entry" | grep -oE '"object_type":"[^"]*"' | head -1 | sed 's/.*:"//; s/"$//')
    echo "Agenda.Style.type: $tp"
    echo "Agenda.Style.object_type: $ot"
fi
