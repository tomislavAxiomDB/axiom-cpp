-- Native relational representation of the frozen five-operation workload.
-- Amounts are integer cents. Padding matches the original non-key payload.
CREATE TABLE bench_shape (
    warehouses bigint NOT NULL, districts bigint NOT NULL, customers bigint NOT NULL,
    items bigint NOT NULL, initial_orders bigint NOT NULL, lines bigint NOT NULL,
    stock_window bigint NOT NULL, stock_threshold bigint NOT NULL, value_bytes bigint NOT NULL
);
CREATE TABLE warehouses (w bigint PRIMARY KEY, ytd bigint NOT NULL, padding bytea NOT NULL);
CREATE TABLE districts (w bigint NOT NULL, d bigint NOT NULL, next_order bigint NOT NULL,
    ytd bigint NOT NULL, padding bytea NOT NULL, PRIMARY KEY(w,d));
CREATE TABLE customers (w bigint NOT NULL, d bigint NOT NULL, c bigint NOT NULL,
    balance bigint NOT NULL, payments bigint NOT NULL, deliveries bigint NOT NULL,
    padding bytea NOT NULL, PRIMARY KEY(w,d,c));
CREATE TABLE items (i bigint PRIMARY KEY, price bigint NOT NULL, padding bytea NOT NULL);
CREATE TABLE stocks (w bigint NOT NULL, i bigint NOT NULL, quantity bigint NOT NULL,
    ytd bigint NOT NULL, orders bigint NOT NULL, padding bytea NOT NULL, PRIMARY KEY(w,i));
CREATE TABLE orders (w bigint NOT NULL, d bigint NOT NULL, o bigint NOT NULL, c bigint NOT NULL,
    carrier bigint NOT NULL, lines bigint NOT NULL, padding bytea NOT NULL, PRIMARY KEY(w,d,o));
CREATE INDEX orders_by_customer ON orders(w,d,c,o);
CREATE TABLE order_lines (w bigint NOT NULL, d bigint NOT NULL, o bigint NOT NULL, l bigint NOT NULL,
    i bigint NOT NULL, quantity bigint NOT NULL, amount bigint NOT NULL, delivered bigint NOT NULL,
    carrier bigint NOT NULL, padding bytea NOT NULL, PRIMARY KEY(w,d,o,l));
CREATE TABLE new_orders (w bigint NOT NULL, d bigint NOT NULL, o bigint NOT NULL, PRIMARY KEY(w,d,o));
CREATE TABLE histories (h bigint PRIMARY KEY, w bigint NOT NULL, d bigint NOT NULL, c bigint NOT NULL,
    amount bigint NOT NULL, padding bytea NOT NULL);

-- The client claims disjoint ranges from the shared load queue. Native
-- INSERT SELECT keeps row generation and automatic index maintenance in the
-- server. The caller retains its existing one-transaction-per-loader scope.
CREATE FUNCTION bench_load_chunk(t integer, first_row bigint, end_row bigint)
RETURNS bigint LANGUAGE plpgsql AS $$
DECLARE s bench_shape; n bigint;
BEGIN
    IF first_row < 0 OR end_row <= first_row THEN RAISE EXCEPTION 'invalid load range'; END IF;
    SELECT * INTO STRICT s FROM bench_shape;
    CASE t
    WHEN 1 THEN
        INSERT INTO warehouses SELECT seq+1,0,decode(repeat('00',(s.value_bytes-9)::integer),'hex')
            FROM generate_series(first_row,end_row-1) seq;
    WHEN 2 THEN
        INSERT INTO districts SELECT seq/s.districts+1,seq%s.districts+1,s.initial_orders+1,0,
            decode(repeat('00',(s.value_bytes-17)::integer),'hex') FROM generate_series(first_row,end_row-1) seq;
    WHEN 3 THEN
        INSERT INTO customers SELECT seq/(s.districts*s.customers)+1,(seq/s.customers)%s.districts+1,
            seq%s.customers+1,0,0,0,decode(repeat('00',(s.value_bytes-25)::integer),'hex')
            FROM generate_series(first_row,end_row-1) seq;
    WHEN 4 THEN
        INSERT INTO items SELECT seq+1,100+(seq+1)%10000,decode(repeat('00',(s.value_bytes-9)::integer),'hex')
            FROM generate_series(first_row,end_row-1) seq;
    WHEN 5 THEN
        INSERT INTO stocks SELECT seq/s.items+1,seq%s.items+1,100,0,0,
            decode(repeat('00',(s.value_bytes-25)::integer),'hex') FROM generate_series(first_row,end_row-1) seq;
    WHEN 6 THEN
        INSERT INTO orders SELECT seq/(s.districts*s.initial_orders)+1,(seq/s.initial_orders)%s.districts+1,
            seq%s.initial_orders+1,1+(seq%s.initial_orders)%s.customers,0,s.lines,
            decode(repeat('00',(s.value_bytes-25)::integer),'hex') FROM generate_series(first_row,end_row-1) seq;
    WHEN 8 THEN
        INSERT INTO new_orders SELECT seq/(s.districts*s.initial_orders)+1,(seq/s.initial_orders)%s.districts+1,
            seq%s.initial_orders+1 FROM generate_series(first_row,end_row-1) seq;
    WHEN 7 THEN
        INSERT INTO order_lines SELECT seq/(s.districts*s.initial_orders*s.lines)+1,
            (seq/(s.initial_orders*s.lines))%s.districts+1,(seq/s.lines)%s.initial_orders+1,seq%s.lines+1,
            1+(seq%(s.initial_orders*s.lines))%s.items,5,
            5*(100+(1+(seq%(s.initial_orders*s.lines))%s.items)%10000),0,0,
            decode(repeat('00',(s.value_bytes-41)::integer),'hex') FROM generate_series(first_row,end_row-1) seq;
    ELSE RAISE EXCEPTION 'invalid load table';
    END CASE;
    GET DIAGNOSTICS n = ROW_COUNT;
    IF n <> end_row-first_row THEN RAISE EXCEPTION 'load range count mismatch'; END IF;
    RETURN n * CASE WHEN t=6 THEN 2 ELSE 1 END;
END $$;

CREATE FUNCTION bench_new_order(p_w bigint,p_d bigint,p_c bigint) RETURNS TABLE(order_id bigint,cents bigint)
LANGUAGE plpgsql AS $$
DECLARE s bench_shape; next_id bigint; line record; customer_id bigint;
BEGIN
    SELECT * INTO STRICT s FROM bench_shape;
    UPDATE districts SET next_order=next_order+1 WHERE w=p_w AND d=p_d RETURNING next_order-1 INTO STRICT next_id;
    SELECT c INTO STRICT customer_id FROM customers WHERE w=p_w AND d=p_d AND c=p_c;
    FOR line IN
        SELECT l,x.i,i.price FROM generate_series(1,s.lines) l
        CROSS JOIN LATERAL (SELECT 1+((next_id-1)*s.lines+l-1)%s.items AS i) x JOIN items i USING(i)
        ORDER BY l
    LOOP
        UPDATE stocks SET quantity=CASE WHEN quantity>=15 THEN quantity-5 ELSE quantity+86 END,
            ytd=ytd+5,orders=orders+1 WHERE w=p_w AND i=line.i;
        IF NOT FOUND THEN RAISE EXCEPTION 'missing stock'; END IF;
        INSERT INTO order_lines VALUES(p_w,p_d,next_id,line.l,line.i,5,line.price*5,0,0,
            decode(repeat('00',(s.value_bytes-41)::integer),'hex'));
    END LOOP;
    INSERT INTO orders VALUES(p_w,p_d,next_id,p_c,0,s.lines,decode(repeat('00',(s.value_bytes-25)::integer),'hex'));
    INSERT INTO new_orders VALUES(p_w,p_d,next_id);
    RETURN QUERY SELECT next_id,0::bigint;
END $$;

CREATE FUNCTION bench_payment(p_w bigint,p_d bigint,p_c bigint,p_amount bigint,p_identity bigint)
RETURNS TABLE(order_id bigint,cents bigint) LANGUAGE plpgsql AS $$
DECLARE bytes bigint;
BEGIN
    IF p_amount<=0 THEN RAISE EXCEPTION 'payment must be positive'; END IF;
    SELECT value_bytes INTO STRICT bytes FROM bench_shape;
    UPDATE warehouses SET ytd=ytd+p_amount WHERE w=p_w;
    IF NOT FOUND THEN RAISE EXCEPTION 'missing warehouse'; END IF;
    UPDATE districts SET ytd=ytd+p_amount WHERE w=p_w AND d=p_d;
    IF NOT FOUND THEN RAISE EXCEPTION 'missing district'; END IF;
    UPDATE customers SET balance=balance-p_amount,payments=payments+1 WHERE w=p_w AND d=p_d AND c=p_c;
    IF NOT FOUND THEN RAISE EXCEPTION 'missing customer'; END IF;
    INSERT INTO histories VALUES(p_identity,p_w,p_d,p_c,p_amount,decode(repeat('00',(bytes-33)::integer),'hex'));
    RETURN QUERY SELECT 0::bigint,0::bigint;
END $$;

CREATE FUNCTION bench_order_status(p_w bigint,p_d bigint,p_c bigint)
RETURNS TABLE(order_id bigint,cents bigint) LANGUAGE plpgsql AS $$
DECLARE next_id bigint; customer_id bigint;
BEGIN
    SELECT c INTO STRICT customer_id FROM customers WHERE w=p_w AND d=p_d AND c=p_c;
    SELECT o INTO next_id FROM orders WHERE w=p_w AND d=p_d AND c=p_c ORDER BY o DESC LIMIT 1;
    IF NOT FOUND THEN RETURN QUERY SELECT 0::bigint,0::bigint; RETURN; END IF;
    RETURN QUERY SELECT o.o,coalesce(sum(l.amount),0)::bigint FROM orders o
        JOIN order_lines l ON l.w=o.w AND l.d=o.d AND l.o=o.o
        WHERE o.w=p_w AND o.d=p_d AND o.o=next_id GROUP BY o.o;
END $$;

CREATE FUNCTION bench_delivery(p_w bigint,p_d bigint,p_carrier bigint)
RETURNS TABLE(order_id bigint,cents bigint) LANGUAGE plpgsql AS $$
DECLARE next_id bigint; district_id bigint; customer_id bigint; old_carrier bigint; total bigint;
BEGIN
    IF p_carrier<=0 THEN RAISE EXCEPTION 'carrier must be positive'; END IF;
    SELECT d INTO STRICT district_id FROM districts WHERE w=p_w AND d=p_d FOR UPDATE;
    SELECT o INTO next_id FROM new_orders WHERE w=p_w AND d=p_d ORDER BY o LIMIT 1 FOR UPDATE;
    IF NOT FOUND THEN RETURN QUERY SELECT 0::bigint,0::bigint; RETURN; END IF;
    SELECT c,carrier INTO STRICT customer_id,old_carrier FROM orders WHERE w=p_w AND d=p_d AND o=next_id FOR UPDATE;
    IF old_carrier<>0 THEN RAISE EXCEPTION 'delivered order remains queued'; END IF;
    UPDATE orders SET carrier=p_carrier WHERE w=p_w AND d=p_d AND o=next_id;
    WITH changed AS (UPDATE order_lines SET delivered=1,carrier=p_carrier
        WHERE w=p_w AND d=p_d AND o=next_id RETURNING amount)
    SELECT sum(amount)::bigint INTO total FROM changed;
    UPDATE customers SET balance=balance+total,deliveries=deliveries+1 WHERE w=p_w AND d=p_d AND c=customer_id;
    IF NOT FOUND THEN RAISE EXCEPTION 'missing customer'; END IF;
    DELETE FROM new_orders WHERE w=p_w AND d=p_d AND o=next_id;
    RETURN QUERY SELECT next_id,total;
END $$;

CREATE FUNCTION bench_stock_level(p_w bigint,p_d bigint)
RETURNS TABLE(order_id bigint,cents bigint) LANGUAGE sql AS $$
    SELECT 0::bigint,count(*) FROM stocks st
    WHERE st.w=p_w AND st.quantity<(SELECT stock_threshold FROM bench_shape)
      AND st.i IN (SELECT DISTINCT l.i FROM order_lines l JOIN districts d ON d.w=l.w AND d.d=l.d
          CROSS JOIN bench_shape s WHERE d.w=p_w AND d.d=p_d
          AND l.o>=greatest(1,d.next_order-s.stock_window) AND l.o<d.next_order)
$$;
