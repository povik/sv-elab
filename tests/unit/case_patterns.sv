module overlap_arms(input logic [3:0] s, output logic [2:0] y);
	always_comb begin
		y = 3'd0;
		casez (s)
			4'b1???: y = 3'd1;
			4'b10??: y = 3'd2; // covered by 1???
			4'b11??: y = 3'd3; // covered by 1???
			4'b0???: y = 3'd4;
			4'b0000: y = 3'd5; // covered by 0???
		endcase
	end

	always_comb
		if (^s !== 'x)
			assert(y == (s[3] ? 3'd1 : 3'd4));
endmodule

module literal_x_pattern(input logic [1:0] s, output logic [1:0] y);
	always_comb begin
		y = 2'd0;
		case (s)
			2'b0x: y = 2'd1; // never matches a two-valued selector
			2'b00: y = 2'd2;
			2'b01: y = 2'd3;
			default: y = 2'd0;
		endcase
	end

	always_comb
		if (^s !== 'x)
			assert(y == (s == 2'd0 ? 2'd2 : s == 2'd1 ? 2'd3 : 2'd0));
endmodule

module dynamic_compare(input logic [1:0] s, input logic [1:0] d, output logic [1:0] y);
	always_comb begin
		y = 2'd3;
		case (s)
			2'd0: y = 2'd0;
			d: y = d;
			2'd1: y = 2'd1;
			default: y = 2'd3;
		endcase
	end

	always_comb
		if (^s !== 'x && ^d !== 'x)
			assert(y == (s == 2'd0 ? 2'd0 : s == d ? d : s == 2'd1 ? 2'd1 : 2'd3));
endmodule

module const_dispatch(input logic [1:0] sel, output logic [1:0] y);
	always_comb begin
		y = 2'd3;
		casez ({1'b0, sel})
			3'b000: y = 2'd0;
			3'b01?: y = 2'd1;
			3'b100: y = 2'd2; // dead: dispatch high bit is 0
		endcase
	end

	always_comb
		if (^sel !== 'x)
			assert(y == (sel == 2'd0 ? 2'd0 : sel[1] ? 2'd1 : 2'd3));
endmodule

module full_case_no_default(input logic [1:0] s, output logic [1:0] y);
	always_comb
		casez (s)
			2'b0?: y = 2'd1;
			2'b1?: y = 2'd2;
		endcase

	always_comb
		if (^s !== 'x)
			assert(y == (s[1] ? 2'd2 : 2'd1));
endmodule

module wide_priority_cover(input logic [16:0] s, output logic [4:0] y);
	always_comb
		casez (s)
			17'b00000000000000000: y = 5'd0;
			17'b00000000000000001: y = 5'd1;
			17'b0000000000000001?: y = 5'd2;
			17'b000000000000001??: y = 5'd3;
			17'b00000000000001???: y = 5'd4;
			17'b0000000000001????: y = 5'd5;
			17'b000000000001?????: y = 5'd6;
			17'b00000000001??????: y = 5'd7;
			17'b0000000001???????: y = 5'd8;
			17'b000000001????????: y = 5'd9;
			17'b00000001?????????: y = 5'd10;
			17'b0000001??????????: y = 5'd11;
			17'b000001???????????: y = 5'd12;
			17'b00001????????????: y = 5'd13;
			17'b0001?????????????: y = 5'd14;
			17'b001??????????????: y = 5'd15;
			17'b01???????????????: y = 5'd16;
			17'b1????????????????: y = 5'd17;
		endcase

	function automatic logic [4:0] expected(input logic [16:0] v);
		logic [4:0] r = 5'd0;
		for (int i = 0; i < 17; i++)
			if (v[i])
				r = 5'(i + 1);
		return r;
	endfunction

	always_comb
		if (^s !== 'x)
			assert(y == expected(s));
endmodule
