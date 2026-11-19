-- Do direction
for row=cnt_row,1,-1 do
	for col=1,cnt_col do
		cur=get_tile(row,col)
		if(cur~=0)then
			n=row-1
			while(n>=1)do
				ne=get_tile(n,col)
				if(ne~=0)then
					if(ne==cur)then
						set_tile(row,col,cur+ne)
						set_tile(n,col,0)
						add_score(cur+ne)
					end
					break
				end
				n=n-1
			end
		end
	end
end
for row=cnt_row,2,-1 do
	for col=1,cnt_col do
		cur=get_tile(row,col)
		if(cur==0)then
			n=row-1
			while(n>=1)do
				ne=get_tile(n,col)
				if(ne~=0)then
					set_tile(row,col,ne)
					set_tile(n,col,0)
					break
				end
				n=n-1
			end
		end
	end
end
after_move()
