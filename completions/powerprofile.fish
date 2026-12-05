# fish completion for powerprofile
# Install as: ~/.config/fish/completions/powerprofile.fish
#         or: /usr/share/fish/vendor_completions.d/powerprofile.fish

set -l commands status list auto set reset request release watch

function __powerprofile_profiles
    powerprofile list 2>/dev/null
end

# No positional arguments take files.
complete -c powerprofile -f

complete -c powerprofile -n "not __fish_seen_subcommand_from $commands" -a status  -d 'Print the AC state and live values'
complete -c powerprofile -n "not __fish_seen_subcommand_from $commands" -a list    -d 'Print the profile names'
complete -c powerprofile -n "not __fish_seen_subcommand_from $commands" -a auto    -d 'Apply your choice, else the request, else the default'
complete -c powerprofile -n "not __fish_seen_subcommand_from $commands" -a set     -d 'Choose a profile for this power source'
complete -c powerprofile -n "not __fish_seen_subcommand_from $commands" -a reset   -d 'Forget your choice for this power source'
complete -c powerprofile -n "not __fish_seen_subcommand_from $commands" -a request -d 'Hooks: ask for a profile'
complete -c powerprofile -n "not __fish_seen_subcommand_from $commands" -a release -d 'Hooks: withdraw a request'
complete -c powerprofile -n "not __fish_seen_subcommand_from $commands" -a watch   -d 'Set the refresh rate of each profile in your session'

complete -c powerprofile -n "__fish_seen_subcommand_from set request release" -a '(__powerprofile_profiles)'

complete -c powerprofile -n "__fish_seen_subcommand_from watch" -l once   -d 'Apply the current rate once and exit'
complete -c powerprofile -n "__fish_seen_subcommand_from watch" -l output -d 'Use this output instead of the internal panel' -x
complete -c powerprofile -n "__fish_seen_subcommand_from watch" -l exec   -d 'Run COMMAND RATE [OUTPUT] instead' -x -a '(__fish_complete_command)'

complete -c powerprofile -l dry-run -d 'Print what would be done'
complete -c powerprofile -l config  -d 'Read another config file' -r -F
complete -c powerprofile -l verbose -d 'Log actions to stderr'
complete -c powerprofile -l version -d 'Print version and exit'
complete -c powerprofile -l help    -d 'Print help and exit'
