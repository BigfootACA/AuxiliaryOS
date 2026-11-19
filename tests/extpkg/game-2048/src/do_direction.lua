-- Do direction
function do_direction(direction)
	logger.info("start")
	for row=1,cnt_row do
		for col=1,cnt_col do
			cur=get_tile(row,col)
			if(cur~=0)then
				n=row+1
				while(n<=cnt_row)do
					ne=get_tile(n,col)
					if(ne~=0)then
						if(ne==cur)then
							set_tile(row,col,ne+ne)
							set_tile(n,col,0)
						end
						n=cnt_row+1
						goto ccc
					end
					n=n+1
				end
				::ccc::
			end
		end
	end
	for row=1,cnt_row-1 do
		for col=1,cnt_col do
			cur=get_tile(row,col)
			print(string.format("%d %d = %d",row-1,col-1,cur))
			if(cur==0)then
				n=row+1
				print("n="..n)
				while(n<=cnt_row)do
					ne=get_tile(n,col)
					print("on "..ne)
					if(ne~=0)then
						set_tile(row,col,ne)
						set_tile(n,col,0)
						n=cnt_row+1
					end
					n=n+1
				end
			end
		end
	end
	apply_tiles(tiles,cnt_col,cnt_row)
end
