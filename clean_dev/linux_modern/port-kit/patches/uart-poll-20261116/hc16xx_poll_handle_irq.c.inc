/*
 * D3100 UART0 can leave IIR.NO_INT set with an empty transmitter and THRI
 * enabled. In irq0 mode there is no hardware IRQ to restart the software
 * queue. Poll pending TX through the normal locked 8250 handler as well;
 * that handler still checks LSR.THRE, flow control, and the queued data.
 * Keep normal RX/error/modem handling and the existing bounded poll timer.
 */
static int hc16xx_poll_handle_irq(struct uart_port *port)
{
	struct uart_8250_port *up = up_to_u8250p(port);
	unsigned int iir;
	int pm_status;
	int handled = 0;

	/* Match the generic handler's runtime-PM contract. */
	pm_status = pm_runtime_get_if_active(port->dev);
	if (!pm_status)
		return 0;

	/* Also serialize the acknowledging IIR read against console output. */
	{
		guard(uart_port_lock_check_sysrq_irqsave)(port);

		iir = serial_port_in(port, UART_IIR);
		if (!(iir & UART_IIR_NO_INT) || (up->ier & UART_IER_THRI)) {
			serial8250_handle_irq_locked(port, iir);
			handled = 1;
		}
	}

	if (pm_status > 0)
		pm_runtime_put_autosuspend(port->dev);

	return handled;
}

