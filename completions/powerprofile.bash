# bash completion for powerprofile
# Install as: $BASH_COMPLETION_USER_DIR/completions/powerprofile
#         or: /usr/share/bash-completion/completions/powerprofile
# Requires the bash-completion package (for _init_completion).

_powerprofile()
{
	local cur prev words cword split i cmd=
	_init_completion -s || return

	case "$prev" in
	--config)
		_filedir
		return
		;;
	--exec)
		COMPREPLY=( $(compgen -c -- "$cur") )
		return
		;;
	--output)
		return
		;;
	set|request|release)
		local IFS=$'\n'
		COMPREPLY=( $(compgen -W \
			"$(powerprofile list 2>/dev/null)" -- "$cur") )
		return
		;;
	esac

	# Handled a --opt=value split that matched no case above.
	$split && return

	for ((i = 1; i < cword; i++)); do
		case ${words[i]} in
		--config|--exec|--output) ((i++)) ;;
		-*) ;;
		*) cmd=${words[i]}; break ;;
		esac
	done

	if [[ $cur == -* ]]; then
		local opts='--dry-run --config --verbose --version --help'
		[[ $cmd == watch ]] && opts+=' --once --output --exec'
		COMPREPLY=( $(compgen -W "$opts" -- "$cur") )
	elif [[ -z $cmd ]]; then
		COMPREPLY=( $(compgen -W 'status list auto set reset request
			release watch' -- "$cur") )
	fi
}
complete -F _powerprofile powerprofile
