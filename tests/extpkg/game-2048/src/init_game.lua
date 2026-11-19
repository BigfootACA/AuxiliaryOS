-- Init 2048 game
math.randomseed(os.time())
tiles=find_tile_objs(cnt_col,cnt_row)
load_tiles_store(tiles,cnt_col,cnt_row)
if(is_empty())then reset_game() end
save_game_store(tiles,cnt_col,cnt_row)
apply_tiles(tiles,cnt_col,cnt_row)
