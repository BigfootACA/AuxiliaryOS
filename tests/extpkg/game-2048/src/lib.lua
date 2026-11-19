-- Generic Function and variables
function find_tile_objs(cols,rows)
	local tile={}
	for row=1,rows do
		tile[row]={}
		for col=1,cols do
			local x=string.format("x%d%d",row-1,col-1)
			local t=string.format("t%d%d",row-1,col-1)
			tile[row][col]={}
			tile[row][col].num=0
			tile[row][col].updated=true
			tile[row][col].btn=render:find_lvgl_obj(x)
			tile[row][col].txt=render:find_lvgl_obj(t)
			if(not tile[row][col].btn or not tile[row][col].txt)then
				return error(string.format("tile %d%d not found",col-1,row-1))
			end
		end
	end
	tile.broken=false
	tile.score={} tile.score.cur={} tile.score.best={}
	tile.score.cur.num=0 tile.score.best.num=0
	tile.score.cur.txt=render:find_lvgl_obj("score-cur")
	tile.score.best.txt=render:find_lvgl_obj("score-best")
	return tile
end
function save_game_store(tiles,cols,rows)
	local str=""
	local score=base_key..".score"
	local best=base_key..".best"
	local last=base_key..".last"
	for row=1,rows do for col=1,cols do
		local tile=tiles[row][col]
		if(str~="")then str=str.."," end
		str=str..tostring(tile.num)
	end end
	conf.set_integer(best,tiles.score.best.num)
	conf.set_integer(score,tiles.score.cur.num)
	conf.set_string(last,str)
end
function load_tiles_store(tiles,cols,rows)
	local parsed={}
	local score=base_key..".score"
	local best=base_key..".best"
	local last=base_key..".last"
	if(not conf.exists(last))then return false end
	if(conf.exists(best))then tiles.score.best.num=conf.get_integer(best,0) end
	if(conf.exists(score))then tiles.score.cur.num=conf.get_integer(score,0) end
	local data=conf.get_string(last)
	for field in string.gmatch(data,"([^,]+)")do
		table.insert(parsed,field)
	end
	if(#parsed~=cols*rows)then
		logger.warn("parsed tiles not match, skip")
		return false
	end
	local col=1
	local row=1
	for _,tile in pairs(parsed) do
		local num=tonumber(tile)
		if(tiles[row][col].num~=num)then
			tiles[row][col].num=num
			tiles[row][col].updated=false
		end
		col=col+1
		if(col>cols)then col=1 row=row+1 end
	end
	return true
end
function get_color(num)
	if(num==0)    then return 0x776e65,0xccc1b4 end
	if(num==2)    then return 0x776e65,0xeee4da end
	if(num==4)    then return 0x776e65,0xeee1c9 end
	if(num==8)    then return 0xf9f6f2,0xf3b27a end
	if(num==16)   then return 0xf9f6f2,0xf69664 end
	if(num==32)   then return 0xf9f6f2,0xf77c5f end
	if(num==64)   then return 0xf9f6f2,0xf75f3b end
	if(num==128)  then return 0xf9f6f2,0xedd073 end
	if(num==256)  then return 0xf9f6f2,0xedcc62 end
	if(num==512)  then return 0xf9f6f2,0xedc950 end
	if(num==1024) then return 0xf9f6f2,0xedc53f end
	if(num==2048) then return 0xf9f6f2,0xedc22e end
	return 0xf9f6f2,0x3c3a33
end
function apply_tiles(tiles,cols,rows)
	tiles.score.cur.txt:label_set_text(tostring(tiles.score.cur.num))
	tiles.score.best.txt:label_set_text(tostring(tiles.score.best.num))
	for row=1,rows do for col=1,cols do
		local tile=tiles[row][col]
		if(not tile.updated)then
			if(tile.num==0)then val=""
			else val=string.format("%d",tile.num) end
			local fg,bg=get_color(tile.num)
			tile.txt:label_set_text(val)
			tile.btn:obj_set_local_style_prop("bg-color",bg,0)
			tile.btn:obj_set_local_style_prop("text-color",fg,0)
			tile.updated=true
		end
	end end
end
function get_tile(row,col)
	return tiles[row][col].num
end
function set_tile(row,col,v)
	tiles[row][col].num=v
	tiles[row][col].updated=false
end
function add_random_tile()
	for row=1,cnt_row do for col=1,cnt_col do
		cur=get_tile(row,col)
		if(cur==0)then
			local num=math.random(0,2)*2
			if(num>0)then set_tile(row,col,num) return end
		end
	end end
end
function after_move()
	if(tiles.score.cur.num>tiles.score.best.num)then
		tiles.score.best.num=tiles.score.cur.num
		if(not tiles.broken)then
			tiles.broken=true
			snackbar.show_text("You have reached your all-time best score!")
		end
	end
	add_random_tile()
	apply_tiles(tiles,cnt_col,cnt_row)
	save_game_store(tiles,cnt_col,cnt_row)
end
function is_empty()
	for row=1,cnt_row do for col=1,cnt_col do
		if(get_tile(row,col)~=0)then return false end
	end end
	return true
end
function add_score(num) tiles.score.cur.num=tiles.score.cur.num+num end
function reset_game()
	for row=1,cnt_row do for col=1,cnt_col do
		set_tile(row,col,0)
	end end
	tiles.score.cur.num=0
	tiles.broken=false
	add_random_tile()
	add_random_tile()
	apply_tiles(tiles,cnt_col,cnt_row)
	save_game_store(tiles,cnt_col,cnt_row)
end