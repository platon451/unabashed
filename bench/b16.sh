# Looking up commands that do not exist, as `hash rg`, `command -v` and
# configure's AC_CHECK_PROG do: a search of every PATH directory each
# time. Uses the caller's PATH, so compare shells only in one session.
for ((i=0; i<200; i++)); do
    command -v "nosuch-$i" && echo found
    hash "nosuch-$i" 2>/dev/null && echo hashed
done
echo "$i"
