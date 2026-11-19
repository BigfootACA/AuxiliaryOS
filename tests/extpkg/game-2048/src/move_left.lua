-- Do direction
for row=1,cnt_row do
	for col=1,cnt_col do
		cur=get_tile(row,col)
		if(cur~=0)then
			n=col+1
			while(n<=cnt_col)do
				ne=get_tile(row,n)
				if(ne~=0)then
					if(ne==cur)then
						set_tile(row,col,cur+ne)
						set_tile(row,n,0)
						add_score(cur+ne)
					end
					break
				end
				n=n+1
			end
		end
	end
end
for row=1,cnt_row do
	for col=1,cnt_col-1 do
		cur=get_tile(row,col)
		if(cur==0)then
			n=col+1
			while(n<=cnt_col)do
				ne=get_tile(row,n)
				if(ne~=0)then
					set_tile(row,col,ne)
					set_tile(row,n,0)
					n=cnt_col+1
				end
				break
			end
		end
	end
end
after_move()
