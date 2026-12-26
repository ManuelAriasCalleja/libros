# Para los guiones del paquete: «t <en español> <en inglés>» da el texto en el idioma del sistema. Como el
# programa: en español para quien lo tiene en una lengua de España, y en inglés para los demás.
case ${LC_ALL:-${LC_MESSAGES:-${LANG:-}}} in
es | es[_.@]* | ca | ca[_.@]* | gl | gl[_.@]* | eu | eu[_.@]* | ast | ast[_.@]* | an | an[_.@]*) in_spanish=1 ;;
*) in_spanish= ;;
esac
t() { if [ -n "$in_spanish" ]; then printf '%s\n' "$1"; else printf '%s\n' "$2"; fi; }
