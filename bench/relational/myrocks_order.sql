-- Statements are separated by the marker below, not by internal procedure semicolons.
-- All application tables and automatic indexes use MyRocks. No foreign keys are
-- claimed: this workload preserves the same application-level relationships as
-- the Axiom and PostgreSQL arms. Amounts are integer cents.
CREATE TABLE bench_shape (
    warehouses BIGINT UNSIGNED PRIMARY KEY, districts BIGINT UNSIGNED NOT NULL,
    customers BIGINT UNSIGNED NOT NULL, items BIGINT UNSIGNED NOT NULL,
    initial_orders BIGINT UNSIGNED NOT NULL, `lines` BIGINT UNSIGNED NOT NULL,
    stock_window BIGINT UNSIGNED NOT NULL, stock_threshold BIGINT UNSIGNED NOT NULL,
    value_bytes BIGINT UNSIGNED NOT NULL
) ENGINE=ROCKSDB;
-- statement
CREATE TABLE warehouses (w BIGINT UNSIGNED PRIMARY KEY, ytd BIGINT UNSIGNED NOT NULL,
    padding VARBINARY(128) NOT NULL) ENGINE=ROCKSDB;
-- statement
CREATE TABLE districts (w BIGINT UNSIGNED NOT NULL, d BIGINT UNSIGNED NOT NULL,
    next_order BIGINT UNSIGNED NOT NULL, ytd BIGINT UNSIGNED NOT NULL,
    padding VARBINARY(128) NOT NULL, PRIMARY KEY(w,d)) ENGINE=ROCKSDB;
-- statement
CREATE TABLE customers (w BIGINT UNSIGNED NOT NULL, d BIGINT UNSIGNED NOT NULL, c BIGINT UNSIGNED NOT NULL,
    balance BIGINT NOT NULL, payments BIGINT UNSIGNED NOT NULL, deliveries BIGINT UNSIGNED NOT NULL,
    padding VARBINARY(128) NOT NULL, PRIMARY KEY(w,d,c)) ENGINE=ROCKSDB;
-- statement
CREATE TABLE items (i BIGINT UNSIGNED PRIMARY KEY, price BIGINT UNSIGNED NOT NULL,
    padding VARBINARY(128) NOT NULL) ENGINE=ROCKSDB;
-- statement
CREATE TABLE stocks (w BIGINT UNSIGNED NOT NULL, i BIGINT UNSIGNED NOT NULL, quantity BIGINT UNSIGNED NOT NULL,
    ytd BIGINT UNSIGNED NOT NULL, orders BIGINT UNSIGNED NOT NULL, padding VARBINARY(128) NOT NULL,
    PRIMARY KEY(w,i)) ENGINE=ROCKSDB;
-- statement
CREATE TABLE orders (w BIGINT UNSIGNED NOT NULL, d BIGINT UNSIGNED NOT NULL, o BIGINT UNSIGNED NOT NULL,
    c BIGINT UNSIGNED NOT NULL, carrier BIGINT UNSIGNED NOT NULL, `lines` BIGINT UNSIGNED NOT NULL,
    padding VARBINARY(128) NOT NULL, PRIMARY KEY(w,d,o), INDEX orders_by_customer(w,d,c,o)) ENGINE=ROCKSDB;
-- statement
CREATE TABLE order_lines (w BIGINT UNSIGNED NOT NULL, d BIGINT UNSIGNED NOT NULL, o BIGINT UNSIGNED NOT NULL,
    l BIGINT UNSIGNED NOT NULL, i BIGINT UNSIGNED NOT NULL, quantity BIGINT UNSIGNED NOT NULL,
    amount BIGINT UNSIGNED NOT NULL, delivered BIGINT UNSIGNED NOT NULL, carrier BIGINT UNSIGNED NOT NULL,
    padding VARBINARY(128) NOT NULL, PRIMARY KEY(w,d,o,l)) ENGINE=ROCKSDB;
-- statement
CREATE TABLE new_orders (w BIGINT UNSIGNED NOT NULL, d BIGINT UNSIGNED NOT NULL, o BIGINT UNSIGNED NOT NULL,
    PRIMARY KEY(w,d,o)) ENGINE=ROCKSDB;
-- statement
CREATE TABLE histories (h BIGINT UNSIGNED PRIMARY KEY, w BIGINT UNSIGNED NOT NULL, d BIGINT UNSIGNED NOT NULL,
    c BIGINT UNSIGNED NOT NULL, amount BIGINT UNSIGNED NOT NULL, padding VARBINARY(128) NOT NULL) ENGINE=ROCKSDB;
-- statement
CREATE PROCEDURE bench_new_order(IN p_w BIGINT UNSIGNED, IN p_d BIGINT UNSIGNED, IN p_c BIGINT UNSIGNED,
    IN p_amount BIGINT UNSIGNED, IN p_identity BIGINT UNSIGNED, IN p_commit BOOLEAN)
BEGIN
    DECLARE next_id, customer_id, line_id, item_id, price_cents, n_lines, n_items, bytes, seen BIGINT UNSIGNED;
    DECLARE finished BOOLEAN DEFAULT FALSE;
    DECLARE item_cursor CURSOR FOR
        SELECT q.seq,i.i,i.price FROM seq_1_to_$LINES$ q JOIN items i
        ON i.i=1+((next_id-1)*n_lines+q.seq-1)%n_items ORDER BY q.seq;
    DECLARE CONTINUE HANDLER FOR NOT FOUND SET finished=TRUE;
    DECLARE EXIT HANDLER FOR SQLEXCEPTION BEGIN ROLLBACK; RESIGNAL; END;
    START TRANSACTION;
    SELECT `lines`,items,value_bytes INTO n_lines,n_items,bytes FROM bench_shape;
    SELECT next_order INTO next_id FROM districts WHERE w=p_w AND d=p_d FOR UPDATE;
    SELECT c INTO customer_id FROM customers WHERE w=p_w AND d=p_d AND c=p_c;
    IF finished THEN SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT='missing new-order parent'; END IF;
    UPDATE districts SET next_order=next_id+1 WHERE w=p_w AND d=p_d;
    SET seen=0;
    OPEN item_cursor;
    line_loop: LOOP
        FETCH item_cursor INTO line_id,item_id,price_cents;
        IF finished THEN LEAVE line_loop; END IF;
        UPDATE stocks SET quantity=CASE WHEN quantity>=15 THEN quantity-5 ELSE quantity+86 END,
            ytd=ytd+5,orders=orders+1 WHERE w=p_w AND i=item_id;
        IF ROW_COUNT()<>1 THEN SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT='missing stock'; END IF;
        INSERT INTO order_lines VALUES(p_w,p_d,next_id,line_id,item_id,5,price_cents*5,0,0,
            UNHEX(REPEAT('00',bytes-41)));
        SET seen=seen+1;
    END LOOP;
    CLOSE item_cursor;
    IF seen<>n_lines THEN SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT='missing order items'; END IF;
    INSERT INTO orders VALUES(p_w,p_d,next_id,p_c,0,n_lines,UNHEX(REPEAT('00',bytes-25)));
    INSERT INTO new_orders VALUES(p_w,p_d,next_id);
    IF p_commit THEN COMMIT; ELSE ROLLBACK; END IF;
    SELECT next_id AS order_id,CAST(0 AS UNSIGNED) AS cents;
END;
-- statement
CREATE PROCEDURE bench_payment(IN p_w BIGINT UNSIGNED, IN p_d BIGINT UNSIGNED, IN p_c BIGINT UNSIGNED,
    IN p_amount BIGINT UNSIGNED, IN p_identity BIGINT UNSIGNED, IN p_commit BOOLEAN)
BEGIN
    DECLARE bytes BIGINT UNSIGNED;
    DECLARE EXIT HANDLER FOR SQLEXCEPTION BEGIN ROLLBACK; RESIGNAL; END;
    START TRANSACTION;
    IF p_amount=0 THEN SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT='payment must be positive'; END IF;
    SELECT value_bytes INTO bytes FROM bench_shape;
    UPDATE warehouses SET ytd=ytd+p_amount WHERE w=p_w;
    IF ROW_COUNT()<>1 THEN SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT='missing warehouse'; END IF;
    UPDATE districts SET ytd=ytd+p_amount WHERE w=p_w AND d=p_d;
    IF ROW_COUNT()<>1 THEN SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT='missing district'; END IF;
    UPDATE customers SET balance=balance-CAST(p_amount AS SIGNED),payments=payments+1
        WHERE w=p_w AND d=p_d AND c=p_c;
    IF ROW_COUNT()<>1 THEN SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT='missing customer'; END IF;
    INSERT INTO histories VALUES(p_identity,p_w,p_d,p_c,p_amount,UNHEX(REPEAT('00',bytes-33)));
    IF p_commit THEN COMMIT; ELSE ROLLBACK; END IF;
    SELECT CAST(0 AS UNSIGNED) AS order_id,CAST(0 AS UNSIGNED) AS cents;
END;
-- statement
CREATE PROCEDURE bench_order_status(IN p_w BIGINT UNSIGNED, IN p_d BIGINT UNSIGNED, IN p_c BIGINT UNSIGNED,
    IN p_amount BIGINT UNSIGNED, IN p_identity BIGINT UNSIGNED, IN p_commit BOOLEAN)
BEGIN
    DECLARE next_id, customer_id, total BIGINT UNSIGNED DEFAULT 0;
    DECLARE missing BOOLEAN DEFAULT FALSE;
    DECLARE CONTINUE HANDLER FOR NOT FOUND SET missing=TRUE;
    DECLARE EXIT HANDLER FOR SQLEXCEPTION BEGIN ROLLBACK; RESIGNAL; END;
    START TRANSACTION;
    SELECT c INTO customer_id FROM customers WHERE w=p_w AND d=p_d AND c=p_c;
    IF missing THEN SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT='missing customer'; END IF;
    SELECT o INTO next_id FROM orders WHERE w=p_w AND d=p_d AND c=p_c ORDER BY o DESC LIMIT 1;
    IF NOT missing THEN
        SELECT COALESCE(SUM(l.amount),0) INTO total FROM orders o JOIN order_lines l
            ON l.w=o.w AND l.d=o.d AND l.o=o.o WHERE o.w=p_w AND o.d=p_d AND o.o=next_id;
    END IF;
    IF p_commit THEN COMMIT; ELSE ROLLBACK; END IF;
    SELECT next_id AS order_id,total AS cents;
END;
-- statement
CREATE PROCEDURE bench_delivery(IN p_w BIGINT UNSIGNED, IN p_d BIGINT UNSIGNED, IN p_c BIGINT UNSIGNED,
    IN p_amount BIGINT UNSIGNED, IN p_identity BIGINT UNSIGNED, IN p_commit BOOLEAN)
BEGIN
    DECLARE next_id, district_id, customer_id, old_carrier, total BIGINT UNSIGNED DEFAULT 0;
    DECLARE missing BOOLEAN DEFAULT FALSE;
    DECLARE CONTINUE HANDLER FOR NOT FOUND SET missing=TRUE;
    DECLARE EXIT HANDLER FOR SQLEXCEPTION BEGIN ROLLBACK; RESIGNAL; END;
    START TRANSACTION;
    IF p_identity=0 THEN SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT='carrier must be positive'; END IF;
    SELECT d INTO district_id FROM districts WHERE w=p_w AND d=p_d FOR UPDATE;
    IF missing THEN SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT='missing district'; END IF;
    SELECT o INTO next_id FROM new_orders WHERE w=p_w AND d=p_d ORDER BY o LIMIT 1 FOR UPDATE;
    IF NOT missing THEN
        SELECT c,carrier INTO customer_id,old_carrier FROM orders WHERE w=p_w AND d=p_d AND o=next_id FOR UPDATE;
        IF missing OR old_carrier<>0 THEN SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT='invalid queued order'; END IF;
        UPDATE orders SET carrier=p_identity WHERE w=p_w AND d=p_d AND o=next_id;
        SELECT SUM(amount) INTO total FROM order_lines WHERE w=p_w AND d=p_d AND o=next_id;
        UPDATE order_lines SET delivered=1,carrier=p_identity WHERE w=p_w AND d=p_d AND o=next_id;
        UPDATE customers SET balance=balance+CAST(total AS SIGNED),deliveries=deliveries+1
            WHERE w=p_w AND d=p_d AND c=customer_id;
        IF ROW_COUNT()<>1 THEN SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT='missing customer'; END IF;
        DELETE FROM new_orders WHERE w=p_w AND d=p_d AND o=next_id;
    END IF;
    IF p_commit THEN COMMIT; ELSE ROLLBACK; END IF;
    SELECT next_id AS order_id,total AS cents;
END;
-- statement
CREATE PROCEDURE bench_stock_level(IN p_w BIGINT UNSIGNED, IN p_d BIGINT UNSIGNED, IN p_c BIGINT UNSIGNED,
    IN p_amount BIGINT UNSIGNED, IN p_identity BIGINT UNSIGNED, IN p_commit BOOLEAN)
BEGIN
    DECLARE next_id, window_size, threshold, total BIGINT UNSIGNED;
    DECLARE EXIT HANDLER FOR NOT FOUND BEGIN ROLLBACK; SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT='missing stock-level parent'; END;
    DECLARE EXIT HANDLER FOR SQLEXCEPTION BEGIN ROLLBACK; RESIGNAL; END;
    START TRANSACTION;
    SELECT stock_window,stock_threshold INTO window_size,threshold FROM bench_shape;
    SELECT next_order INTO next_id FROM districts WHERE w=p_w AND d=p_d;
    SELECT COUNT(*) INTO total FROM
        (SELECT DISTINCT i FROM order_lines WHERE w=p_w AND d=p_d
            AND o>=IF(next_id>window_size,next_id-window_size,1) AND o<next_id) recent
        JOIN stocks st ON st.w=p_w AND st.i=recent.i WHERE st.quantity<threshold;
    IF p_commit THEN COMMIT; ELSE ROLLBACK; END IF;
    SELECT CAST(0 AS UNSIGNED) AS order_id,total AS cents;
END;
