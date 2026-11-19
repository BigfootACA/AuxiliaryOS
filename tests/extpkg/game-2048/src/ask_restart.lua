-- Ask for restart game
msgbox.create_yesno(
	"Are you sure you want to restart game?",
	function(id)
		if(id==0)then reset_game() end
		return false
	end
)
