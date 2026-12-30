#!/bin/bash -ex

verbose=0
git_verbose=0
max_jobs=16

resultdir="$(mktemp -d)"
resultfile="$resultdir/version_check_results.txt"
aheadfile="$resultdir/version_check_ahead_results.txt"
trap 'rm -rf "$resultdir"' EXIT

if [ "$1" = "-v" ]; then
    verbose=1
elif [ "$1" = "-vv" ]; then
    verbose=1
    git_verbose=1
fi

# Limit concurrent jobs
job_control()
{
    while [ "$(jobs | wc -l)" -ge "$max_jobs" ]; do
        sleep 0.1
    done
}

git_call()
{
    if [ "$git_verbose" -eq 1 ]; then
        eval "git $@"
    elif [[ "$1" == "fetch" ]]; then
        eval "git $@ >/dev/null 2>&1"
    else
        eval "git $@ 2>/dev/null"
    fi
}

check_tags()
{
    local path=$(echo "$1" | sed 's:/*$::')

    echo "Checking $path"

    # Keep going with the local tags if a remote can't be reached
    if ! git_call fetch --prune --all; then
        echo "$path: fetch failed, using local tags"
        echo "$path" > "$resultdir/${path//\//_}.failed"
    fi

    # Get the latest tag (by commit date, not tag name)
    local tag_list=$(git_call rev-list --tags --max-count=1)
    local latest_tag=$(git_call describe --tags "$tag_list")
    local highest_tag=$(git_call tag -l | sort -V | tail -n1)

    # Get the current tag
    local current_tag=$(git_call describe --tags --abbrev=0)

    if [ -n "$latest_tag" ] || [ -n "$highest_tag" ]; then

        if [ -n "$current_tag" ]; then

            if [ "$verbose" -eq 1 ]; then
                echo "$path -> latest: $latest_tag, highest: $highest_tag, current: $current_tag"
            fi

            local ts0=$(git_call log -1 --format=%ct $highest_tag)
            local ts1=$(git_call log -1 --format=%ct $latest_tag)
            local ts2=$(git_call log -1 --format=%ct $current_tag)

            # Count the commits since the current tag
            local ahead=$(git_call rev-list --count "$current_tag..HEAD")

            if (( ts0 > ts2 )) || (( ts1 > ts2 )); then
                if [ "$verbose" -eq 1 ]; then
                    echo -e "\t $path: latest is newer"
                elif [ "$verbose" -eq 0 ]; then
                    echo "$path -> latest: $latest_tag, highest: $highest_tag, current: $current_tag"
                fi

                echo "$path -> latest: $latest_tag, highest: $highest_tag, current: $current_tag" > "$resultdir/${path//\//_}.txt"
            elif (( ahead > 0 )); then
                if [ "$verbose" -eq 1 ]; then
                    echo -e "\t $path: $ahead commits ahead of $current_tag"
                fi

                echo "$path -> current: $current_tag (+$ahead commits)" > "$resultdir/${path//\//_}.ahead"
            fi

        elif [ "$verbose" -eq 1 ]; then
            echo "$path -> latest: $latest_tag, highest: $highest_tag"
        fi
    elif [ "$verbose" -eq 1 ]; then

        if [ -n "$current_tag" ]; then
            echo "$path -> current: $current_tag"
        else
            echo "$path -> no tags found"
        fi
    fi
}

# Fetch and check repositories multi threaded
for submoduledir in */ ;
do
    cd "$submoduledir" || continue

    if [ -e ".git" ]; then
        job_control
        check_tags "$submoduledir" &
    else
        for sub in */ ;
        do
            if [ -e "$sub/.git" ]; then
                cd "$sub" || continue
                job_control
                check_tags "$submoduledir$sub" &
                cd .. || exit
            fi
        done
    fi

    cd .. || exit
done

# Wait for all background jobs to finish
wait

# Merge all job results
cat "$resultdir"/*.txt > "$resultfile" 2>/dev/null || : > "$resultfile"
cat "$resultdir"/*.ahead > "$aheadfile" 2>/dev/null || : > "$aheadfile"

print_results()
{
    local file="$1"
    local max_len=0
    local line left right len

    # Find the max length of the paths (before '->')
    while read -r line; do
        left="${line%%->*}"
        len=$(echo -n "$left" | wc -c)
        if (( len > max_len )); then
            max_len=$len
        fi
    done < "$file"

    # Print with padding so '->' lines up
    while read -r line; do
        left="${line%%->*}"
        right="${line#*->}"
        right=$(echo "$right" | sed 's/^[[:space:]]*//')
        printf "%-${max_len}s -> %s\n" "$left" "$right"
    done < "$file"
}

# Print results
echo -e "\n\nResult:\n"
print_results "$resultfile"

if [ -s "$aheadfile" ]; then
    echo -e "\n\nNo newer tag, but not on a release tag:\n"
    print_results "$aheadfile"
fi

if compgen -G "$resultdir/*.failed" > /dev/null; then
    echo -e "\n\nFetch failed, results may be outdated:\n"
    cat "$resultdir"/*.failed
fi
