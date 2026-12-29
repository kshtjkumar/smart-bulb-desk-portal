"""PlatformIO pre-build patch for SparkFun VL53L5CX Arduino Library v1.0.3.

Fixes eleven upstream hardware-safety and bus-efficiency defects without touching global caches:
  1. vl53l5cx_api.cpp: _vl53l5cx_poll_for_answer() & vl53l5cx_stop_ranging()
     missing return/break on I2C error / timeout (prevents permanent TWDT boot-loop).
  2. SparkFun_VL53L5CX_IO.cpp: readMultipleBytes() returning false (0 == OK) on
     NACK/timeout instead of VL53L5CX_STATUS_ERROR (255), plus exact byte-count check.
  3. SparkFun_VL53L5CX_IO.cpp: readMultipleBytes() sending 16-bit registerAddress + offset
     at the start of every chunk before requestFrom() (prevents corrupt multi-chunk reads
     after Wire.requestFrom() emits an I2C STOP at chunk boundaries).
  4. SparkFun_VL53L5CX_Library.cpp: begin() checking (rev != REV && dev != DEV)
     instead of ||.
  5. SparkFun_VL53L5CX_Library_Constants.h: I2C_BUFFER_SIZE 32 -> 128 (4x faster
     86 KB ULD upload; paired with Wire.setBufferSize(256) before Wire.begin()).
  6. platform.cpp: WaitMs() feeds ESP32 TWDT when active.
  7. platform.h: disables 6 unused VL53L5CX output blocks (ambient, spad_count,
     signal_rate, sigma, reflectance, motion_indicator) so 4x4 ranging frames shrink
     from 524B (5 I2C chunks) to 124B (1 single atomic <=128B I2C read!).
  8. vl53l5cx_api.cpp: vl53l5cx_get_ranging_data() aborts immediately on RdMulti
     error, validates 4-byte alignment ((msize & 3U) == 0U), exact 8-byte ST UI footer
     boundary (i + 8U == data_read_size, non-all-0xFF), destination sizeof(), and presence
     of all enabled core ranging blocks (NB_TARGET_DETECTED, DISTANCE, TARGET_STATUS) in a
     validation pass BEFORE touching p_results or running distance_mm[i] /= 4.
  9. SparkFun_VL53L5CX_IO.cpp: writeMultipleBytes() uses block write(&buffer[startSpot], len)
     instead of 86,000 byte-wise virtual calls during ULD firmware upload.
  10. platform.cpp: RdByte() routes through error-checked readMultipleBytes(..., 1)
      instead of ignoring NACK/short-read errors and returning 0 with 0xFF garbage.
  11. vl53l5cx_api.cpp: vl53l5cx_init(), vl53l5cx_set_resolution(),
      vl53l5cx_start_ranging(), vl53l5cx_set_power_mode(), vl53l5cx_stop_ranging(),
      and vl53l5cx_check_data_ready() abort immediately on non-zero status instead
      of cascading through ten 2.0s _vl53l5cx_poll_for_answer() timeouts (~20.1s freeze)
      or corrupting streamcount from stale temp_buffer bytes on RdMulti failure.
"""

from pathlib import Path

try:
    Import("env")  # type: ignore[name-defined]
except NameError:
    env = None  # Allows standalone py_compile / CLI checks outside SCons


def _patch_file(path: Path, replacements: list[tuple[str, ...]]) -> None:
    text = path.read_text(encoding="utf-8")
    changed = False
    for entry in replacements:
        label, old, new = entry[0], entry[1], entry[2]
        legacy_olds = entry[3:]
        if new in text:
            continue
        matched_old = old if old in text else next((leg for leg in legacy_olds if leg in text), None)
        if matched_old is None:
            raise RuntimeError(
                f"[patch_vl53l5cx] Expected upstream snippet '{label}' not found in {path}"
            )
        text = text.replace(matched_old, new, 1)
        changed = True
    if changed:
        path.write_text(text, encoding="utf-8")
        print(f"[patch_vl53l5cx] Patched {path.name}")


PATCH_SPECS: list[tuple[str, list[tuple[str, ...]]]] = [
    (
        "vl53l5cx_api.cpp",
        [
            (
                "poll_for_answer_timeout_exit",
                """\tdo
\t{
\t\tstatus |= RdMulti(&(p_dev->platform), address, p_dev->temp_buffer, size);
\t\tstatus |= WaitMs(&(p_dev->platform), 10);

\t\tif (timeout >= (uint8_t)200) /* 2s timeout */
\t\t{
\t\t\tstatus |= p_dev->temp_buffer[2];
\t\t}
\t\telse
\t\t{
\t\t\tif ((size >= (uint8_t)4) && (p_dev->temp_buffer[2] >= (uint8_t)0x7f))
\t\t\t{
\t\t\t\tstatus |= VL53L5CX_MCU_ERROR;
\t\t\t}
\t\t\telse
\t\t\t{
\t\t\t\ttimeout++;
\t\t\t}
\t\t}
\t} while ((p_dev->temp_buffer[pos] & mask) != expected_value);""",
                """\tdo
\t{
\t\tstatus |= RdMulti(&(p_dev->platform), address, p_dev->temp_buffer, size);
\t\tif (status != VL53L5CX_STATUS_OK)
\t\t{
\t\t\treturn status;
\t\t}
\t\tstatus |= WaitMs(&(p_dev->platform), 10);

\t\tif (timeout >= (uint8_t)200) /* 2s timeout */
\t\t{
\t\t\tstatus |= VL53L5CX_STATUS_ERROR;
\t\t\treturn status;
\t\t}
\t\telse
\t\t{
\t\t\tif ((size >= (uint8_t)4) && (p_dev->temp_buffer[2] >= (uint8_t)0x7f))
\t\t\t{
\t\t\t\tstatus |= VL53L5CX_MCU_ERROR;
\t\t\t\treturn status;
\t\t\t}
\t\t\telse
\t\t\t{
\t\t\t\ttimeout++;
\t\t\t}
\t\t}
\t} while ((p_dev->temp_buffer[pos] & mask) != expected_value);""",
            ),
            (
                "stop_ranging_timeout_break",
                """\t\t\tif (timeout > (uint16_t)500)
\t\t\t{
\t\t\t\tstatus = VL53L5CX_STATUS_ERROR;
\t\t\t}""",
                """\t\t\tif (status != VL53L5CX_STATUS_OK)
\t\t\t{
\t\t\t\tbreak;
\t\t\t}
\t\t\tif (timeout > (uint16_t)500)
\t\t\t{
\t\t\t\tstatus = VL53L5CX_STATUS_ERROR;
\t\t\t\tbreak;
\t\t\t}""",
            ),
            (
                "offset_xtalk_dci_early_abort_on_status_error",
                """\t(void)memcpy(&(p_dev->temp_buffer[0x1E0]), footer, 8);
\tstatus |= WrMulti(&(p_dev->platform), 0x2e18, p_dev->temp_buffer, VL53L5CX_OFFSET_BUFFER_SIZE);
\tstatus |= _vl53l5cx_poll_for_answer(p_dev, 4, 1, VL53L5CX_UI_CMD_STATUS, 0xff, 0x03);""",
                """\t(void)memcpy(&(p_dev->temp_buffer[0x1E0]), footer, 8);
\tstatus |= WrMulti(&(p_dev->platform), 0x2e18, p_dev->temp_buffer, VL53L5CX_OFFSET_BUFFER_SIZE);
\tif (status != VL53L5CX_STATUS_OK) { return status; }
\tstatus |= _vl53l5cx_poll_for_answer(p_dev, 4, 1, VL53L5CX_UI_CMD_STATUS, 0xff, 0x03);""",
            ),
            (
                "send_xtalk_early_abort_on_status_error",
                """\tstatus |= WrMulti(&(p_dev->platform), 0x2cf8, p_dev->temp_buffer, VL53L5CX_XTALK_BUFFER_SIZE);
\tstatus |= _vl53l5cx_poll_for_answer(p_dev, 4, 1, VL53L5CX_UI_CMD_STATUS, 0xff, 0x03);""",
                """\tstatus |= WrMulti(&(p_dev->platform), 0x2cf8, p_dev->temp_buffer, VL53L5CX_XTALK_BUFFER_SIZE);
\tif (status != VL53L5CX_STATUS_OK) { return status; }
\tstatus |= _vl53l5cx_poll_for_answer(p_dev, 4, 1, VL53L5CX_UI_CMD_STATUS, 0xff, 0x03);""",
            ),
            (
                "init_sw_reboot_early_abort_on_status_error",
                """\t/* SW reboot sequence */
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x0009, 0x04);
\tstatus |= WrByte(&(p_dev->platform), 0x000F, 0x40);
\tstatus |= WrByte(&(p_dev->platform), 0x000A, 0x03);
\tstatus |= RdByte(&(p_dev->platform), 0x7FFF, &tmp);
\tstatus |= WrByte(&(p_dev->platform), 0x000C, 0x01);
\tstatus |= WrByte(&(p_dev->platform), 0x0101, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x0102, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x010A, 0x01);
\tstatus |= WrByte(&(p_dev->platform), 0x4002, 0x01);
\tstatus |= WrByte(&(p_dev->platform), 0x4002, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x010A, 0x03);
\tstatus |= WrByte(&(p_dev->platform), 0x0103, 0x01);
\tstatus |= WrByte(&(p_dev->platform), 0x000C, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x000F, 0x43);
\tstatus |= WaitMs(&(p_dev->platform), 1);""",
                """\t/* SW reboot sequence */
\tif ((status |= WrByte(&(p_dev->platform), 0x7fff, 0x00)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x0009, 0x04)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x000F, 0x40)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x000A, 0x03)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= RdByte(&(p_dev->platform), 0x7FFF, &tmp)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x000C, 0x01)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x0101, 0x00)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x0102, 0x00)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x010A, 0x01)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x4002, 0x01)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x4002, 0x00)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x010A, 0x03)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x0103, 0x01)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x000C, 0x00)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x000F, 0x43)) != VL53L5CX_STATUS_OK) { return status; }
\tstatus |= WaitMs(&(p_dev->platform), 1);""",
                """\t/* SW reboot sequence */
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x00);
\tif (status != VL53L5CX_STATUS_OK) { return status; }
\tstatus |= WrByte(&(p_dev->platform), 0x0009, 0x04);
\tstatus |= WrByte(&(p_dev->platform), 0x000F, 0x40);
\tstatus |= WrByte(&(p_dev->platform), 0x000A, 0x03);
\tstatus |= RdByte(&(p_dev->platform), 0x7FFF, &tmp);
\tstatus |= WrByte(&(p_dev->platform), 0x000C, 0x01);
\tstatus |= WrByte(&(p_dev->platform), 0x0101, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x0102, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x010A, 0x01);
\tstatus |= WrByte(&(p_dev->platform), 0x4002, 0x01);
\tstatus |= WrByte(&(p_dev->platform), 0x4002, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x010A, 0x03);
\tstatus |= WrByte(&(p_dev->platform), 0x0103, 0x01);
\tstatus |= WrByte(&(p_dev->platform), 0x000C, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x000F, 0x43);
\tstatus |= WaitMs(&(p_dev->platform), 1);""",
            ),
            (
                "dci_read_write_replace_early_abort_on_status_error",
                """\t\t/* Request data reading from FW */
\t\tstatus |= WrMulti(&(p_dev->platform), (VL53L5CX_UI_CMD_END - (uint16_t)11), cmd, sizeof(cmd));
\t\tstatus |= _vl53l5cx_poll_for_answer(p_dev, 4, 1, VL53L5CX_UI_CMD_STATUS, 0xff, 0x03);

\t\t/* Read new data sent (4 bytes header + data_size + 8 bytes footer) */
\t\tstatus |= RdMulti(&(p_dev->platform), VL53L5CX_UI_CMD_START, p_dev->temp_buffer, rd_size);""",
                """\t\t/* Request data reading from FW */
\t\tstatus |= WrMulti(&(p_dev->platform), (VL53L5CX_UI_CMD_END - (uint16_t)11), cmd, sizeof(cmd));
\t\tif (status != VL53L5CX_STATUS_OK) { return status; }
\t\tstatus |= _vl53l5cx_poll_for_answer(p_dev, 4, 1, VL53L5CX_UI_CMD_STATUS, 0xff, 0x03);
\t\tif (status != VL53L5CX_STATUS_OK) { return status; }

\t\t/* Read new data sent (4 bytes header + data_size + 8 bytes footer) */
\t\tstatus |= RdMulti(&(p_dev->platform), VL53L5CX_UI_CMD_START, p_dev->temp_buffer, rd_size);
\t\tif (status != VL53L5CX_STATUS_OK) { return status; }""",
            ),
            (
                "dci_write_and_replace_early_abort_on_status_error",
                """\t\t/* Send data to FW */
\t\tstatus |= WrMulti(&(p_dev->platform), address, p_dev->temp_buffer, (uint32_t)((uint32_t)data_size + (uint32_t)12));
\t\tstatus |= _vl53l5cx_poll_for_answer(p_dev, 4, 1, VL53L5CX_UI_CMD_STATUS, 0xff, 0x03);

\t\tSwapBuffer(data, data_size);
\t}

\treturn status;
}

uint8_t vl53l5cx_dci_replace_data(VL53L5CX_Configuration *p_dev, uint8_t *data, uint32_t index, uint16_t data_size, uint8_t *new_data, uint16_t new_data_size, uint16_t new_data_pos)
{
\tuint8_t status = VL53L5CX_STATUS_OK;

\tstatus |= vl53l5cx_dci_read_data(p_dev, data, index, data_size);
\t(void)memcpy(&(data[new_data_pos]), new_data, new_data_size);
\tstatus |= vl53l5cx_dci_write_data(p_dev, data, index, data_size);""",
                """\t\t/* Send data to FW */
\t\tstatus |= WrMulti(&(p_dev->platform), address, p_dev->temp_buffer, (uint32_t)((uint32_t)data_size + (uint32_t)12));
\t\tif (status == VL53L5CX_STATUS_OK)
\t\t{
\t\t\tstatus |= _vl53l5cx_poll_for_answer(p_dev, 4, 1, VL53L5CX_UI_CMD_STATUS, 0xff, 0x03);
\t\t}

\t\tSwapBuffer(data, data_size);
\t}

\treturn status;
}

uint8_t vl53l5cx_dci_replace_data(VL53L5CX_Configuration *p_dev, uint8_t *data, uint32_t index, uint16_t data_size, uint8_t *new_data, uint16_t new_data_size, uint16_t new_data_pos)
{
\tuint8_t status = VL53L5CX_STATUS_OK;

\tstatus |= vl53l5cx_dci_read_data(p_dev, data, index, data_size);
\tif (status != VL53L5CX_STATUS_OK) { return status; }
\t(void)memcpy(&(data[new_data_pos]), new_data, new_data_size);
\tstatus |= vl53l5cx_dci_write_data(p_dev, data, index, data_size);""",
            ),
            (
                "init_early_abort_on_status_error",
                """\tstatus |= WrByte(&(p_dev->platform), 0x000F, 0x40);
\tstatus |= WrByte(&(p_dev->platform), 0x000A, 0x01);
\tstatus |= WaitMs(&(p_dev->platform), 100);

\t/* Wait for sensor booted (several ms required to get sensor ready ) */
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x00);
\tstatus |= _vl53l5cx_poll_for_answer(p_dev, 1, 0, 0x06, 0xff, 1);

\tstatus |= WrByte(&(p_dev->platform), 0x000E, 0x01);
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x02);

\t/* Enable FW access */
\tstatus |= WrByte(&(p_dev->platform), 0x03, 0x0D);
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x01);
\tstatus |= _vl53l5cx_poll_for_answer(p_dev, 1, 0, 0x21, 0x10, 0x10);
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x00);

\t/* Enable host access to GO1 */
\tstatus |= WrByte(&(p_dev->platform), 0x0C, 0x01);

\t/* Power ON status */
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x101, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x102, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x010A, 0x01);
\tstatus |= WrByte(&(p_dev->platform), 0x4002, 0x01);
\tstatus |= WrByte(&(p_dev->platform), 0x4002, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x010A, 0x03);
\tstatus |= WrByte(&(p_dev->platform), 0x103, 0x01);
\tstatus |= WrByte(&(p_dev->platform), 0x400F, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x21A, 0x43);
\tstatus |= WrByte(&(p_dev->platform), 0x21A, 0x03);
\tstatus |= WrByte(&(p_dev->platform), 0x21A, 0x01);
\tstatus |= WrByte(&(p_dev->platform), 0x21A, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x219, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x21B, 0x00);

\t/* Wake up MCU */
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x000C, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x01);
\tstatus |= WrByte(&(p_dev->platform), 0x0020, 0x07);
\tstatus |= WrByte(&(p_dev->platform), 0x0020, 0x06);
\t/* Download FW into VL53L5 */
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x09);
\tstatus |= WrMulti(&(p_dev->platform), 0, (uint8_t *) &VL53L5CX_FIRMWARE[0], 0x8000);
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x0a);
\tstatus |= WrMulti(&(p_dev->platform), 0, (uint8_t *) & VL53L5CX_FIRMWARE[0x8000], 0x8000);
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x0b);
\tstatus |= WrMulti(&(p_dev->platform), 0, (uint8_t *) & VL53L5CX_FIRMWARE[0x10000], 0x5000);
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x01);

\t/* Check if FW correctly downloaded */
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x02);
\tstatus |= WrByte(&(p_dev->platform), 0x03, 0x0D);
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x01);
\tstatus |= _vl53l5cx_poll_for_answer(p_dev, 1, 0, 0x21, 0x10, 0x10); //0x10
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x0C, 0x01);

\t/* Reset MCU and wait boot */
\tstatus |= WrByte(&(p_dev->platform), 0x7FFF, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x114, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x115, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x116, 0x42);
\tstatus |= WrByte(&(p_dev->platform), 0x117, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x0B, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x0C, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x0B, 0x01);
\tstatus |= _vl53l5cx_poll_for_answer(p_dev, 1, 0, 0x06, 0xff, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x02);

\t/* Get offset NVM data and store them into the offset buffer */
\tstatus |= WrMulti(&(p_dev->platform), 0x2fd8, (uint8_t *)VL53L5CX_GET_NVM_CMD, sizeof(VL53L5CX_GET_NVM_CMD));
\tstatus |= _vl53l5cx_poll_for_answer(p_dev, 4, 0, VL53L5CX_UI_CMD_STATUS, 0xff, 2);

\tstatus |= RdMulti(&(p_dev->platform), VL53L5CX_UI_CMD_START, p_dev->temp_buffer, VL53L5CX_NVM_DATA_SIZE);

\t(void)memcpy(p_dev->offset_data, p_dev->temp_buffer, VL53L5CX_OFFSET_BUFFER_SIZE);

\tstatus |= _vl53l5cx_send_offset_data(p_dev, VL53L5CX_RESOLUTION_4X4);

\t/* Set default Xtalk shape. Send Xtalk to sensor */
\t(void)memcpy(p_dev->xtalk_data, (uint8_t *)VL53L5CX_DEFAULT_XTALK, VL53L5CX_XTALK_BUFFER_SIZE);

\tstatus |= _vl53l5cx_send_xtalk_data(p_dev, VL53L5CX_RESOLUTION_4X4);

\t/* Send default configuration to VL53L5CX firmware */
\tstatus |= WrMulti(&(p_dev->platform), 0x2c34, p_dev->default_configuration, sizeof(VL53L5CX_DEFAULT_CONFIGURATION));

\tstatus |= _vl53l5cx_poll_for_answer(p_dev, 4, 1, VL53L5CX_UI_CMD_STATUS, 0xff, 0x03);

\tstatus |= vl53l5cx_dci_write_data(p_dev, (uint8_t *)&pipe_ctrl, VL53L5CX_DCI_PIPE_CONTROL, (uint16_t)sizeof(pipe_ctrl));

#if VL53L5CX_NB_TARGET_PER_ZONE != 1
\ttmp = VL53L5CX_NB_TARGET_PER_ZONE;
\tstatus |= vl53l5cx_dci_replace_data(p_dev, p_dev->temp_buffer,
\t\t\t\t\t\t\t\t\t\tVL53L5CX_DCI_FW_NB_TARGET, 16,
\t\t\t\t\t\t\t\t\t\t(uint8_t *)&tmp, 1, 0x0C);
#endif

\tstatus |= vl53l5cx_dci_write_data(p_dev, (uint8_t *)&single_range, VL53L5CX_DCI_SINGLE_RANGE, (uint16_t)sizeof(single_range));""",
                """\tif ((status |= WrByte(&(p_dev->platform), 0x000F, 0x40)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x000A, 0x01)) != VL53L5CX_STATUS_OK) { return status; }
\tstatus |= WaitMs(&(p_dev->platform), 100);

\t/* Wait for sensor booted (several ms required to get sensor ready ) */
\tif ((status |= WrByte(&(p_dev->platform), 0x7fff, 0x00)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= _vl53l5cx_poll_for_answer(p_dev, 1, 0, 0x06, 0xff, 1)) != VL53L5CX_STATUS_OK) { return status; }

\tif ((status |= WrByte(&(p_dev->platform), 0x000E, 0x01)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x7fff, 0x02)) != VL53L5CX_STATUS_OK) { return status; }

\t/* Enable FW access */
\tif ((status |= WrByte(&(p_dev->platform), 0x03, 0x0D)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x7fff, 0x01)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= _vl53l5cx_poll_for_answer(p_dev, 1, 0, 0x21, 0x10, 0x10)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x7fff, 0x00)) != VL53L5CX_STATUS_OK) { return status; }

\t/* Enable host access to GO1 */
\tif ((status |= WrByte(&(p_dev->platform), 0x0C, 0x01)) != VL53L5CX_STATUS_OK) { return status; }

\t/* Power ON status */
\tif ((status |= WrByte(&(p_dev->platform), 0x7fff, 0x00)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x101, 0x00)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x102, 0x00)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x010A, 0x01)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x4002, 0x01)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x4002, 0x00)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x010A, 0x03)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x103, 0x01)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x400F, 0x00)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x21A, 0x43)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x21A, 0x03)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x21A, 0x01)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x21A, 0x00)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x219, 0x00)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x21B, 0x00)) != VL53L5CX_STATUS_OK) { return status; }

\t/* Wake up MCU */
\tif ((status |= WrByte(&(p_dev->platform), 0x7fff, 0x00)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x000C, 0x00)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x7fff, 0x01)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x0020, 0x07)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x0020, 0x06)) != VL53L5CX_STATUS_OK) { return status; }
\t/* Download FW into VL53L5 */
\tif ((status |= WrByte(&(p_dev->platform), 0x7fff, 0x09)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrMulti(&(p_dev->platform), 0, (uint8_t *) &VL53L5CX_FIRMWARE[0], 0x8000)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x7fff, 0x0a)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrMulti(&(p_dev->platform), 0, (uint8_t *) & VL53L5CX_FIRMWARE[0x8000], 0x8000)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x7fff, 0x0b)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrMulti(&(p_dev->platform), 0, (uint8_t *) & VL53L5CX_FIRMWARE[0x10000], 0x5000)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x7fff, 0x01)) != VL53L5CX_STATUS_OK) { return status; }

\t/* Check if FW correctly downloaded */
\tif ((status |= WrByte(&(p_dev->platform), 0x7fff, 0x02)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x03, 0x0D)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x7fff, 0x01)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= _vl53l5cx_poll_for_answer(p_dev, 1, 0, 0x21, 0x10, 0x10)) != VL53L5CX_STATUS_OK) { return status; } //0x10
\tif ((status |= WrByte(&(p_dev->platform), 0x7fff, 0x00)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x0C, 0x01)) != VL53L5CX_STATUS_OK) { return status; }

\t/* Reset MCU and wait boot */
\tif ((status |= WrByte(&(p_dev->platform), 0x7FFF, 0x00)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x114, 0x00)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x115, 0x00)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x116, 0x42)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x117, 0x00)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x0B, 0x00)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x0C, 0x00)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x0B, 0x01)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= _vl53l5cx_poll_for_answer(p_dev, 1, 0, 0x06, 0xff, 0x00)) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= WrByte(&(p_dev->platform), 0x7fff, 0x02)) != VL53L5CX_STATUS_OK) { return status; }

\t/* Get offset NVM data and store them into the offset buffer */
\tif ((status |= WrMulti(&(p_dev->platform), 0x2fd8, (uint8_t *)VL53L5CX_GET_NVM_CMD, sizeof(VL53L5CX_GET_NVM_CMD))) != VL53L5CX_STATUS_OK) { return status; }
\tif ((status |= _vl53l5cx_poll_for_answer(p_dev, 4, 0, VL53L5CX_UI_CMD_STATUS, 0xff, 2)) != VL53L5CX_STATUS_OK) { return status; }

\tif ((status |= RdMulti(&(p_dev->platform), VL53L5CX_UI_CMD_START, p_dev->temp_buffer, VL53L5CX_NVM_DATA_SIZE)) != VL53L5CX_STATUS_OK) { return status; }

\t(void)memcpy(p_dev->offset_data, p_dev->temp_buffer, VL53L5CX_OFFSET_BUFFER_SIZE);

\tif ((status |= _vl53l5cx_send_offset_data(p_dev, VL53L5CX_RESOLUTION_4X4)) != VL53L5CX_STATUS_OK) { return status; }

\t/* Set default Xtalk shape. Send Xtalk to sensor */
\t(void)memcpy(p_dev->xtalk_data, (uint8_t *)VL53L5CX_DEFAULT_XTALK, VL53L5CX_XTALK_BUFFER_SIZE);

\tif ((status |= _vl53l5cx_send_xtalk_data(p_dev, VL53L5CX_RESOLUTION_4X4)) != VL53L5CX_STATUS_OK) { return status; }

\t/* Send default configuration to VL53L5CX firmware */
\tif ((status |= WrMulti(&(p_dev->platform), 0x2c34, p_dev->default_configuration, sizeof(VL53L5CX_DEFAULT_CONFIGURATION))) != VL53L5CX_STATUS_OK) { return status; }

\tif ((status |= _vl53l5cx_poll_for_answer(p_dev, 4, 1, VL53L5CX_UI_CMD_STATUS, 0xff, 0x03)) != VL53L5CX_STATUS_OK) { return status; }

\tif ((status |= vl53l5cx_dci_write_data(p_dev, (uint8_t *)&pipe_ctrl, VL53L5CX_DCI_PIPE_CONTROL, (uint16_t)sizeof(pipe_ctrl))) != VL53L5CX_STATUS_OK) { return status; }

#if VL53L5CX_NB_TARGET_PER_ZONE != 1
\ttmp = VL53L5CX_NB_TARGET_PER_ZONE;
\tif ((status |= vl53l5cx_dci_replace_data(p_dev, p_dev->temp_buffer,
\t\t\t\t\t\t\t\t\t\tVL53L5CX_DCI_FW_NB_TARGET, 16,
\t\t\t\t\t\t\t\t\t\t(uint8_t *)&tmp, 1, 0x0C)) != VL53L5CX_STATUS_OK) { return status; }
#endif

\tstatus |= vl53l5cx_dci_write_data(p_dev, (uint8_t *)&single_range, VL53L5CX_DCI_SINGLE_RANGE, (uint16_t)sizeof(single_range));""",
                """\tstatus |= WrByte(&(p_dev->platform), 0x000F, 0x40);
\tstatus |= WrByte(&(p_dev->platform), 0x000A, 0x01);
\tif (status != VL53L5CX_STATUS_OK) { return status; }
\tstatus |= WaitMs(&(p_dev->platform), 100);

\t/* Wait for sensor booted (several ms required to get sensor ready ) */
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x00);
\tif (status != VL53L5CX_STATUS_OK) { return status; }
\tstatus |= _vl53l5cx_poll_for_answer(p_dev, 1, 0, 0x06, 0xff, 1);
\tif (status != VL53L5CX_STATUS_OK) { return status; }

\tstatus |= WrByte(&(p_dev->platform), 0x000E, 0x01);
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x02);

\t/* Enable FW access */
\tstatus |= WrByte(&(p_dev->platform), 0x03, 0x0D);
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x01);
\tif (status != VL53L5CX_STATUS_OK) { return status; }
\tstatus |= _vl53l5cx_poll_for_answer(p_dev, 1, 0, 0x21, 0x10, 0x10);
\tif (status != VL53L5CX_STATUS_OK) { return status; }
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x00);

\t/* Enable host access to GO1 */
\tstatus |= WrByte(&(p_dev->platform), 0x0C, 0x01);

\t/* Power ON status */
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x101, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x102, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x010A, 0x01);
\tstatus |= WrByte(&(p_dev->platform), 0x4002, 0x01);
\tstatus |= WrByte(&(p_dev->platform), 0x4002, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x010A, 0x03);
\tstatus |= WrByte(&(p_dev->platform), 0x103, 0x01);
\tstatus |= WrByte(&(p_dev->platform), 0x400F, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x21A, 0x43);
\tstatus |= WrByte(&(p_dev->platform), 0x21A, 0x03);
\tstatus |= WrByte(&(p_dev->platform), 0x21A, 0x01);
\tstatus |= WrByte(&(p_dev->platform), 0x21A, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x219, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x21B, 0x00);

\t/* Wake up MCU */
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x000C, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x01);
\tstatus |= WrByte(&(p_dev->platform), 0x0020, 0x07);
\tstatus |= WrByte(&(p_dev->platform), 0x0020, 0x06);
\tif (status != VL53L5CX_STATUS_OK) { return status; }
\t/* Download FW into VL53L5 */
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x09);
\tstatus |= WrMulti(&(p_dev->platform), 0, (uint8_t *) &VL53L5CX_FIRMWARE[0], 0x8000);
\tif (status != VL53L5CX_STATUS_OK) { return status; }
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x0a);
\tstatus |= WrMulti(&(p_dev->platform), 0, (uint8_t *) & VL53L5CX_FIRMWARE[0x8000], 0x8000);
\tif (status != VL53L5CX_STATUS_OK) { return status; }
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x0b);
\tstatus |= WrMulti(&(p_dev->platform), 0, (uint8_t *) & VL53L5CX_FIRMWARE[0x10000], 0x5000);
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x01);
\tif (status != VL53L5CX_STATUS_OK) { return status; }

\t/* Check if FW correctly downloaded */
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x02);
\tstatus |= WrByte(&(p_dev->platform), 0x03, 0x0D);
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x01);
\tif (status != VL53L5CX_STATUS_OK) { return status; }
\tstatus |= _vl53l5cx_poll_for_answer(p_dev, 1, 0, 0x21, 0x10, 0x10); //0x10
\tif (status != VL53L5CX_STATUS_OK) { return status; }
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x0C, 0x01);

\t/* Reset MCU and wait boot */
\tstatus |= WrByte(&(p_dev->platform), 0x7FFF, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x114, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x115, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x116, 0x42);
\tstatus |= WrByte(&(p_dev->platform), 0x117, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x0B, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x0C, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x0B, 0x01);
\tif (status != VL53L5CX_STATUS_OK) { return status; }
\tstatus |= _vl53l5cx_poll_for_answer(p_dev, 1, 0, 0x06, 0xff, 0x00);
\tif (status != VL53L5CX_STATUS_OK) { return status; }
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x02);

\t/* Get offset NVM data and store them into the offset buffer */
\tstatus |= WrMulti(&(p_dev->platform), 0x2fd8, (uint8_t *)VL53L5CX_GET_NVM_CMD, sizeof(VL53L5CX_GET_NVM_CMD));
\tif (status != VL53L5CX_STATUS_OK) { return status; }
\tstatus |= _vl53l5cx_poll_for_answer(p_dev, 4, 0, VL53L5CX_UI_CMD_STATUS, 0xff, 2);
\tif (status != VL53L5CX_STATUS_OK) { return status; }

\tstatus |= RdMulti(&(p_dev->platform), VL53L5CX_UI_CMD_START, p_dev->temp_buffer, VL53L5CX_NVM_DATA_SIZE);
\tif (status != VL53L5CX_STATUS_OK) { return status; }

\t(void)memcpy(p_dev->offset_data, p_dev->temp_buffer, VL53L5CX_OFFSET_BUFFER_SIZE);

\tstatus |= _vl53l5cx_send_offset_data(p_dev, VL53L5CX_RESOLUTION_4X4);
\tif (status != VL53L5CX_STATUS_OK) { return status; }

\t/* Set default Xtalk shape. Send Xtalk to sensor */
\t(void)memcpy(p_dev->xtalk_data, (uint8_t *)VL53L5CX_DEFAULT_XTALK, VL53L5CX_XTALK_BUFFER_SIZE);

\tstatus |= _vl53l5cx_send_xtalk_data(p_dev, VL53L5CX_RESOLUTION_4X4);
\tif (status != VL53L5CX_STATUS_OK) { return status; }

\t/* Send default configuration to VL53L5CX firmware */
\tstatus |= WrMulti(&(p_dev->platform), 0x2c34, p_dev->default_configuration, sizeof(VL53L5CX_DEFAULT_CONFIGURATION));
\tif (status != VL53L5CX_STATUS_OK) { return status; }

\tstatus |= _vl53l5cx_poll_for_answer(p_dev, 4, 1, VL53L5CX_UI_CMD_STATUS, 0xff, 0x03);
\tif (status != VL53L5CX_STATUS_OK) { return status; }

\tstatus |= vl53l5cx_dci_write_data(p_dev, (uint8_t *)&pipe_ctrl, VL53L5CX_DCI_PIPE_CONTROL, (uint16_t)sizeof(pipe_ctrl));
\tif (status != VL53L5CX_STATUS_OK) { return status; }

#if VL53L5CX_NB_TARGET_PER_ZONE != 1
\ttmp = VL53L5CX_NB_TARGET_PER_ZONE;
\tstatus |= vl53l5cx_dci_replace_data(p_dev, p_dev->temp_buffer,
\t\t\t\t\t\t\t\t\t\tVL53L5CX_DCI_FW_NB_TARGET, 16,
\t\t\t\t\t\t\t\t\t\t(uint8_t *)&tmp, 1, 0x0C);
\tif (status != VL53L5CX_STATUS_OK) { return status; }
#endif

\tstatus |= vl53l5cx_dci_write_data(p_dev, (uint8_t *)&single_range, VL53L5CX_DCI_SINGLE_RANGE, (uint16_t)sizeof(single_range));""",
            ),
            (
                "set_power_mode_early_abort_on_status_error",
                """\tuint8_t current_power_mode, status = VL53L5CX_STATUS_OK;

\tstatus |= vl53l5cx_get_power_mode(p_dev, &current_power_mode);
\tif (power_mode != current_power_mode)""",
                """\tuint8_t current_power_mode = 0, status = VL53L5CX_STATUS_OK;

\tstatus |= vl53l5cx_get_power_mode(p_dev, &current_power_mode);
\tif (status != VL53L5CX_STATUS_OK) { return status; }
\tif (power_mode != current_power_mode)""",
            ),
            (
                "stop_ranging_entry_and_cleanup_early_abort",
                """\tstatus |= RdMulti(&(p_dev->platform), 0x2FFC, (uint8_t *)&auto_stop_flag, 4);
\tif (auto_stop_flag != (uint32_t)0x4FF)""",
                """\tstatus |= RdMulti(&(p_dev->platform), 0x2FFC, (uint8_t *)&auto_stop_flag, 4);
\tif (status != VL53L5CX_STATUS_OK) { return status; }
\tif (auto_stop_flag != (uint32_t)0x4FF)""",
            ),
            (
                "check_data_ready_guard_on_rdmulti_error",
                """\tstatus |= RdMulti(&(p_dev->platform), 0x0, p_dev->temp_buffer, 4);

\tif ((p_dev->temp_buffer[0] != p_dev->streamcount)""",
                """\tstatus |= RdMulti(&(p_dev->platform), 0x0, p_dev->temp_buffer, 4);
\tif (status != VL53L5CX_STATUS_OK)
\t{
\t\t*p_isReady = 0;
\t\treturn status;
\t}

\tif ((p_dev->temp_buffer[0] != p_dev->streamcount)""",
            ),
            (
                "start_ranging_early_abort_on_status_error",
                """\tstatus |= vl53l5cx_get_resolution(p_dev, &resolution);
\tp_dev->data_read_size = 0;""",
                """\tstatus |= vl53l5cx_get_resolution(p_dev, &resolution);
\tif (status != VL53L5CX_STATUS_OK)
\t{
\t\treturn status;
\t}
\tp_dev->data_read_size = 0;""",
            ),
            (
                "start_ranging_dci_early_abort_on_status_error",
                """\tstatus |= vl53l5cx_dci_write_data(p_dev,
\t\t\t\t\t\t\t\t\t  (uint8_t *)&(output), VL53L5CX_DCI_OUTPUT_LIST,
\t\t\t\t\t\t\t\t\t  (uint16_t)sizeof(output));

\theader_config[0] = p_dev->data_read_size;
\theader_config[1] = i + (uint32_t)1;

\tstatus |= vl53l5cx_dci_write_data(p_dev,
\t\t\t\t\t\t\t\t\t  (uint8_t *)&(header_config), VL53L5CX_DCI_OUTPUT_CONFIG,
\t\t\t\t\t\t\t\t\t  (uint16_t)sizeof(header_config));

\tstatus |= vl53l5cx_dci_write_data(p_dev,
\t\t\t\t\t\t\t\t\t  (uint8_t *)&(output_bh_enable), VL53L5CX_DCI_OUTPUT_ENABLES,
\t\t\t\t\t\t\t\t\t  (uint16_t)sizeof(output_bh_enable));

\t/* Start xshut bypass (interrupt mode) */
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x09, 0x05);
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x02);

\t/* Start ranging session */
\tstatus |= WrMulti(&(p_dev->platform), VL53L5CX_UI_CMD_END - (uint16_t)(4 - 1), (uint8_t *)cmd, sizeof(cmd));
\tstatus |= _vl53l5cx_poll_for_answer(p_dev, 4, 1,
\t\t\t\t\t\t\t\t\t\tVL53L5CX_UI_CMD_STATUS, 0xff, 0x03);""",
                """\tstatus |= vl53l5cx_dci_write_data(p_dev,
\t\t\t\t\t\t\t\t\t  (uint8_t *)&(output), VL53L5CX_DCI_OUTPUT_LIST,
\t\t\t\t\t\t\t\t\t  (uint16_t)sizeof(output));
\tif (status != VL53L5CX_STATUS_OK) { return status; }

\theader_config[0] = p_dev->data_read_size;
\theader_config[1] = i + (uint32_t)1;

\tstatus |= vl53l5cx_dci_write_data(p_dev,
\t\t\t\t\t\t\t\t\t  (uint8_t *)&(header_config), VL53L5CX_DCI_OUTPUT_CONFIG,
\t\t\t\t\t\t\t\t\t  (uint16_t)sizeof(header_config));
\tif (status != VL53L5CX_STATUS_OK) { return status; }

\tstatus |= vl53l5cx_dci_write_data(p_dev,
\t\t\t\t\t\t\t\t\t  (uint8_t *)&(output_bh_enable), VL53L5CX_DCI_OUTPUT_ENABLES,
\t\t\t\t\t\t\t\t\t  (uint16_t)sizeof(output_bh_enable));
\tif (status != VL53L5CX_STATUS_OK) { return status; }

\t/* Start xshut bypass (interrupt mode) */
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x00);
\tstatus |= WrByte(&(p_dev->platform), 0x09, 0x05);
\tstatus |= WrByte(&(p_dev->platform), 0x7fff, 0x02);
\tif (status != VL53L5CX_STATUS_OK) { return status; }

\t/* Start ranging session */
\tstatus |= WrMulti(&(p_dev->platform), VL53L5CX_UI_CMD_END - (uint16_t)(4 - 1), (uint8_t *)cmd, sizeof(cmd));
\tif (status != VL53L5CX_STATUS_OK) { return status; }
\tstatus |= _vl53l5cx_poll_for_answer(p_dev, 4, 1,
\t\t\t\t\t\t\t\t\t\tVL53L5CX_UI_CMD_STATUS, 0xff, 0x03);""",
            ),
            (
                "set_resolution_early_abort_on_status_error",
                """\tswitch (resolution)
\t{
\tcase VL53L5CX_RESOLUTION_4X4:
\t\tstatus |= vl53l5cx_dci_read_data(p_dev, p_dev->temp_buffer, VL53L5CX_DCI_DSS_CONFIG, 16);
\t\tp_dev->temp_buffer[0x04] = 64;
\t\tp_dev->temp_buffer[0x06] = 64;
\t\tp_dev->temp_buffer[0x09] = 4;
\t\tstatus |= vl53l5cx_dci_write_data(p_dev, p_dev->temp_buffer, VL53L5CX_DCI_DSS_CONFIG, 16);

\t\tstatus |= vl53l5cx_dci_read_data(p_dev, p_dev->temp_buffer, VL53L5CX_DCI_ZONE_CONFIG, 8);
\t\tp_dev->temp_buffer[0x00] = 4;
\t\tp_dev->temp_buffer[0x01] = 4;
\t\tp_dev->temp_buffer[0x04] = 8;
\t\tp_dev->temp_buffer[0x05] = 8;
\t\tstatus |= vl53l5cx_dci_write_data(p_dev, p_dev->temp_buffer, VL53L5CX_DCI_ZONE_CONFIG, 8);
\t\tbreak;

\tcase VL53L5CX_RESOLUTION_8X8:
\t\tstatus |= vl53l5cx_dci_read_data(p_dev, p_dev->temp_buffer, VL53L5CX_DCI_DSS_CONFIG, 16);
\t\tp_dev->temp_buffer[0x04] = 16;
\t\tp_dev->temp_buffer[0x06] = 16;
\t\tp_dev->temp_buffer[0x09] = 1;
\t\tstatus |= vl53l5cx_dci_write_data(p_dev, p_dev->temp_buffer, VL53L5CX_DCI_DSS_CONFIG, 16);

\t\tstatus |= vl53l5cx_dci_read_data(p_dev, p_dev->temp_buffer, VL53L5CX_DCI_ZONE_CONFIG, 8);
\t\tp_dev->temp_buffer[0x00] = 8;
\t\tp_dev->temp_buffer[0x01] = 8;
\t\tp_dev->temp_buffer[0x04] = 4;
\t\tp_dev->temp_buffer[0x05] = 4;
\t\tstatus |= vl53l5cx_dci_write_data(p_dev, p_dev->temp_buffer, VL53L5CX_DCI_ZONE_CONFIG, 8);

\t\tbreak;

\tdefault:
\t\tstatus = VL53L5CX_STATUS_INVALID_PARAM;
\t\tbreak;
\t}

\tstatus |= _vl53l5cx_send_offset_data(p_dev, resolution);
\tstatus |= _vl53l5cx_send_xtalk_data(p_dev, resolution);""",
                """\tswitch (resolution)
\t{
\tcase VL53L5CX_RESOLUTION_4X4:
\t\tstatus |= vl53l5cx_dci_read_data(p_dev, p_dev->temp_buffer, VL53L5CX_DCI_DSS_CONFIG, 16);
\t\tif (status != VL53L5CX_STATUS_OK) { return status; }
\t\tp_dev->temp_buffer[0x04] = 64;
\t\tp_dev->temp_buffer[0x06] = 64;
\t\tp_dev->temp_buffer[0x09] = 4;
\t\tstatus |= vl53l5cx_dci_write_data(p_dev, p_dev->temp_buffer, VL53L5CX_DCI_DSS_CONFIG, 16);
\t\tif (status != VL53L5CX_STATUS_OK) { return status; }

\t\tstatus |= vl53l5cx_dci_read_data(p_dev, p_dev->temp_buffer, VL53L5CX_DCI_ZONE_CONFIG, 8);
\t\tif (status != VL53L5CX_STATUS_OK) { return status; }
\t\tp_dev->temp_buffer[0x00] = 4;
\t\tp_dev->temp_buffer[0x01] = 4;
\t\tp_dev->temp_buffer[0x04] = 8;
\t\tp_dev->temp_buffer[0x05] = 8;
\t\tstatus |= vl53l5cx_dci_write_data(p_dev, p_dev->temp_buffer, VL53L5CX_DCI_ZONE_CONFIG, 8);
\t\tbreak;

\tcase VL53L5CX_RESOLUTION_8X8:
\t\tstatus |= vl53l5cx_dci_read_data(p_dev, p_dev->temp_buffer, VL53L5CX_DCI_DSS_CONFIG, 16);
\t\tif (status != VL53L5CX_STATUS_OK) { return status; }
\t\tp_dev->temp_buffer[0x04] = 16;
\t\tp_dev->temp_buffer[0x06] = 16;
\t\tp_dev->temp_buffer[0x09] = 1;
\t\tstatus |= vl53l5cx_dci_write_data(p_dev, p_dev->temp_buffer, VL53L5CX_DCI_DSS_CONFIG, 16);
\t\tif (status != VL53L5CX_STATUS_OK) { return status; }

\t\tstatus |= vl53l5cx_dci_read_data(p_dev, p_dev->temp_buffer, VL53L5CX_DCI_ZONE_CONFIG, 8);
\t\tif (status != VL53L5CX_STATUS_OK) { return status; }
\t\tp_dev->temp_buffer[0x00] = 8;
\t\tp_dev->temp_buffer[0x01] = 8;
\t\tp_dev->temp_buffer[0x04] = 4;
\t\tp_dev->temp_buffer[0x05] = 4;
\t\tstatus |= vl53l5cx_dci_write_data(p_dev, p_dev->temp_buffer, VL53L5CX_DCI_ZONE_CONFIG, 8);

\t\tbreak;

\tdefault:
\t\tstatus = VL53L5CX_STATUS_INVALID_PARAM;
\t\tbreak;
\t}
\tif (status != VL53L5CX_STATUS_OK) { return status; }

\tstatus |= _vl53l5cx_send_offset_data(p_dev, resolution);
\tif (status != VL53L5CX_STATUS_OK) { return status; }
\tstatus |= _vl53l5cx_send_xtalk_data(p_dev, resolution);""",
            ),
            (
                "get_ranging_data_bounds_and_status_guard",
                """\tuint32_t i, j, msize;
\tstatus |= RdMulti(&(p_dev->platform), 0x0, p_dev->temp_buffer, p_dev->data_read_size);
\tp_dev->streamcount = p_dev->temp_buffer[0];
\tSwapBuffer(p_dev->temp_buffer, (uint16_t)p_dev->data_read_size);

\t/* Start conversion at position 16 to avoid headers */
\tfor (i = (uint32_t)16; i < (uint32_t)p_dev->data_read_size; i += (uint32_t)4)
\t{
\t\tbh_ptr = (union Block_header *)&(p_dev->temp_buffer[i]);
\t\tif ((bh_ptr->type > (uint32_t)0x1) && (bh_ptr->type < (uint32_t)0xd))
\t\t{
\t\t\tmsize = bh_ptr->type * bh_ptr->size;
\t\t}
\t\telse
\t\t{
\t\t\tmsize = bh_ptr->size;
\t\t}

\t\tswitch (bh_ptr->idx)
\t\t{
#ifndef VL53L5CX_DISABLE_AMBIENT_PER_SPAD
\t\tcase VL53L5CX_AMBIENT_RATE_IDX:
\t\t\t(void)memcpy(p_results->ambient_per_spad, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_NB_SPADS_ENABLED
\t\tcase VL53L5CX_SPAD_COUNT_IDX:
\t\t\t(void)memcpy(p_results->nb_spads_enabled, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_NB_TARGET_DETECTED
\t\tcase VL53L5CX_NB_TARGET_DETECTED_IDX:
\t\t\t(void)memcpy(p_results->nb_target_detected, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_SIGNAL_PER_SPAD
\t\tcase VL53L5CX_SIGNAL_RATE_IDX:
\t\t\t(void)memcpy(p_results->signal_per_spad, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_RANGE_SIGMA_MM
\t\tcase VL53L5CX_RANGE_SIGMA_MM_IDX:
\t\t\t(void)memcpy(p_results->range_sigma_mm, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_DISTANCE_MM
\t\tcase VL53L5CX_DISTANCE_IDX:
\t\t\t(void)memcpy(p_results->distance_mm, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_REFLECTANCE_PERCENT
\t\tcase VL53L5CX_REFLECTANCE_EST_PC_IDX:
\t\t\t(void)memcpy(p_results->reflectance, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_TARGET_STATUS
\t\tcase VL53L5CX_TARGET_STATUS_IDX:
\t\t\t(void)memcpy(p_results->target_status, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_MOTION_INDICATOR
\t\tcase VL53L5CX_MOTION_DETEC_IDX:
\t\t\t(void)memcpy(&p_results->motion_indicator, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
\t\tdefault:
\t\t\tbreak;
\t\t}
\t\ti += msize;
\t}""",
                """\tuint32_t i, j, msize;
\tuint8_t raw_streamcount = 0U;
\tuint32_t seen_mask = (uint32_t)0U;
\tuint32_t required_mask = (uint32_t)0x80000000U;
\tunion Block_header bh_val;
#ifndef VL53L5CX_DISABLE_NB_TARGET_DETECTED
\trequired_mask |= (uint32_t)1U;
#endif
#ifndef VL53L5CX_DISABLE_DISTANCE_MM
\trequired_mask |= (uint32_t)2U;
#endif
#ifndef VL53L5CX_DISABLE_TARGET_STATUS
\trequired_mask |= (uint32_t)4U;
#endif
\tif ((p_dev->data_read_size < (uint32_t)24U) ||
\t\t((p_dev->data_read_size & (uint32_t)3U) != (uint32_t)0U) ||
\t\t(p_dev->data_read_size > (uint32_t)VL53L5CX_TEMPORARY_BUFFER_SIZE))
\t{
\t\treturn VL53L5CX_STATUS_ERROR;
\t}
\tstatus |= RdMulti(&(p_dev->platform), 0x0, p_dev->temp_buffer, p_dev->data_read_size);
\tif (status != VL53L5CX_STATUS_OK)
\t{
\t\treturn status;
\t}
\traw_streamcount = p_dev->temp_buffer[0];
\tSwapBuffer(p_dev->temp_buffer, (uint16_t)p_dev->data_read_size);

\t/* Pass 1: validate block alignment, bounds, core blocks, and exact 8B UI footer boundary before mutating p_results */
\tfor (i = (uint32_t)16; (i + (uint32_t)4) <= (uint32_t)p_dev->data_read_size; i += (uint32_t)4)
\t{
\t\tif ((i + (uint32_t)8U) == (uint32_t)p_dev->data_read_size)
\t\t{
\t\t\tif ((p_dev->temp_buffer[i] == (uint8_t)0xFFU) &&
\t\t\t\t(p_dev->temp_buffer[i + (uint32_t)1U] == (uint8_t)0xFFU) &&
\t\t\t\t(p_dev->temp_buffer[i + (uint32_t)2U] == (uint8_t)0xFFU) &&
\t\t\t\t(p_dev->temp_buffer[i + (uint32_t)3U] == (uint8_t)0xFFU) &&
\t\t\t\t(p_dev->temp_buffer[i + (uint32_t)4U] == (uint8_t)0xFFU) &&
\t\t\t\t(p_dev->temp_buffer[i + (uint32_t)5U] == (uint8_t)0xFFU) &&
\t\t\t\t(p_dev->temp_buffer[i + (uint32_t)6U] == (uint8_t)0xFFU) &&
\t\t\t\t(p_dev->temp_buffer[i + (uint32_t)7U] == (uint8_t)0xFFU))
\t\t\t{
\t\t\t\treturn VL53L5CX_STATUS_ERROR;
\t\t\t}
\t\t\tseen_mask |= (uint32_t)0x80000000U;
\t\t\tbreak;
\t\t}
\t\t(void)memcpy(&bh_val, &(p_dev->temp_buffer[i]), sizeof(bh_val));
\t\tbh_ptr = &bh_val;
\t\tif (bh_ptr->type == (uint32_t)0xf)
\t\t{
\t\t\treturn VL53L5CX_STATUS_ERROR;
\t\t}
\t\tif ((bh_ptr->type > (uint32_t)0x1) && (bh_ptr->type < (uint32_t)0xd))
\t\t{
\t\t\tmsize = bh_ptr->type * bh_ptr->size;
\t\t}
\t\telse
\t\t{
\t\t\tmsize = bh_ptr->size;
\t\t}
\t\tif (((msize & (uint32_t)3U) != (uint32_t)0U) ||
\t\t\t(msize > ((uint32_t)p_dev->data_read_size - (uint32_t)8U)) ||
\t\t\t((i + (uint32_t)4U + msize) > ((uint32_t)p_dev->data_read_size - (uint32_t)8U)))
\t\t{
\t\t\treturn VL53L5CX_STATUS_ERROR;
\t\t}
\t\tswitch (bh_ptr->idx)
\t\t{
#ifndef VL53L5CX_DISABLE_AMBIENT_PER_SPAD
\t\tcase VL53L5CX_AMBIENT_RATE_IDX:
\t\t\tif ((msize == (uint32_t)0U) || (msize > sizeof(p_results->ambient_per_spad))) return VL53L5CX_STATUS_ERROR;
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_NB_SPADS_ENABLED
\t\tcase VL53L5CX_SPAD_COUNT_IDX:
\t\t\tif ((msize == (uint32_t)0U) || (msize > sizeof(p_results->nb_spads_enabled))) return VL53L5CX_STATUS_ERROR;
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_NB_TARGET_DETECTED
\t\tcase VL53L5CX_NB_TARGET_DETECTED_IDX:
\t\t\tif ((msize == (uint32_t)0U) || (msize > sizeof(p_results->nb_target_detected))) return VL53L5CX_STATUS_ERROR;
\t\t\tseen_mask |= (uint32_t)1U;
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_SIGNAL_PER_SPAD
\t\tcase VL53L5CX_SIGNAL_RATE_IDX:
\t\t\tif ((msize == (uint32_t)0U) || (msize > sizeof(p_results->signal_per_spad))) return VL53L5CX_STATUS_ERROR;
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_RANGE_SIGMA_MM
\t\tcase VL53L5CX_RANGE_SIGMA_MM_IDX:
\t\t\tif ((msize == (uint32_t)0U) || (msize > sizeof(p_results->range_sigma_mm))) return VL53L5CX_STATUS_ERROR;
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_DISTANCE_MM
\t\tcase VL53L5CX_DISTANCE_IDX:
\t\t\tif ((msize == (uint32_t)0U) || (msize > sizeof(p_results->distance_mm))) return VL53L5CX_STATUS_ERROR;
\t\t\tseen_mask |= (uint32_t)2U;
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_REFLECTANCE_PERCENT
\t\tcase VL53L5CX_REFLECTANCE_EST_PC_IDX:
\t\t\tif ((msize == (uint32_t)0U) || (msize > sizeof(p_results->reflectance))) return VL53L5CX_STATUS_ERROR;
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_TARGET_STATUS
\t\tcase VL53L5CX_TARGET_STATUS_IDX:
\t\t\tif ((msize == (uint32_t)0U) || (msize > sizeof(p_results->target_status))) return VL53L5CX_STATUS_ERROR;
\t\t\tseen_mask |= (uint32_t)4U;
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_MOTION_INDICATOR
\t\tcase VL53L5CX_MOTION_DETEC_IDX:
\t\t\tif ((msize == (uint32_t)0U) || (msize > sizeof(p_results->motion_indicator))) return VL53L5CX_STATUS_ERROR;
\t\t\tbreak;
#endif
\t\tdefault:
\t\t\tbreak;
\t\t}
\t\ti += msize;
\t}
\tif ((seen_mask & required_mask) != required_mask)
\t{
\t\treturn VL53L5CX_STATUS_ERROR;
\t}
\tp_dev->streamcount = raw_streamcount;

\t/* Pass 2: commit validated payload blocks into p_results prior to unit scaling */
\tfor (i = (uint32_t)16; (i + (uint32_t)8U) < (uint32_t)p_dev->data_read_size; i += (uint32_t)4)
\t{
\t\t(void)memcpy(&bh_val, &(p_dev->temp_buffer[i]), sizeof(bh_val));
\t\tbh_ptr = &bh_val;
\t\tif ((bh_ptr->type > (uint32_t)0x1) && (bh_ptr->type < (uint32_t)0xd))
\t\t{
\t\t\tmsize = bh_ptr->type * bh_ptr->size;
\t\t}
\t\telse
\t\t{
\t\t\tmsize = bh_ptr->size;
\t\t}

\t\tswitch (bh_ptr->idx)
\t\t{
#ifndef VL53L5CX_DISABLE_AMBIENT_PER_SPAD
\t\tcase VL53L5CX_AMBIENT_RATE_IDX:
\t\t\t(void)memcpy(p_results->ambient_per_spad, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_NB_SPADS_ENABLED
\t\tcase VL53L5CX_SPAD_COUNT_IDX:
\t\t\t(void)memcpy(p_results->nb_spads_enabled, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_NB_TARGET_DETECTED
\t\tcase VL53L5CX_NB_TARGET_DETECTED_IDX:
\t\t\t(void)memcpy(p_results->nb_target_detected, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_SIGNAL_PER_SPAD
\t\tcase VL53L5CX_SIGNAL_RATE_IDX:
\t\t\t(void)memcpy(p_results->signal_per_spad, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_RANGE_SIGMA_MM
\t\tcase VL53L5CX_RANGE_SIGMA_MM_IDX:
\t\t\t(void)memcpy(p_results->range_sigma_mm, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_DISTANCE_MM
\t\tcase VL53L5CX_DISTANCE_IDX:
\t\t\t(void)memcpy(p_results->distance_mm, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_REFLECTANCE_PERCENT
\t\tcase VL53L5CX_REFLECTANCE_EST_PC_IDX:
\t\t\t(void)memcpy(p_results->reflectance, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_TARGET_STATUS
\t\tcase VL53L5CX_TARGET_STATUS_IDX:
\t\t\t(void)memcpy(p_results->target_status, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_MOTION_INDICATOR
\t\tcase VL53L5CX_MOTION_DETEC_IDX:
\t\t\t(void)memcpy(&p_results->motion_indicator, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
\t\tdefault:
\t\t\tbreak;
\t\t}
\t\ti += msize;
\t}""",
                """\tuint32_t i, j, msize;
\tuint8_t raw_streamcount = 0U;
\tuint32_t seen_mask = (uint32_t)0U;
\tuint32_t required_mask = (uint32_t)0x80000000U;
\tunion Block_header bh_val;
#ifndef VL53L5CX_DISABLE_NB_TARGET_DETECTED
\trequired_mask |= (uint32_t)1U;
#endif
#ifndef VL53L5CX_DISABLE_DISTANCE_MM
\trequired_mask |= (uint32_t)2U;
#endif
#ifndef VL53L5CX_DISABLE_TARGET_STATUS
\trequired_mask |= (uint32_t)4U;
#endif
\tif ((p_dev->data_read_size < (uint32_t)24U) ||
\t\t((p_dev->data_read_size & (uint32_t)3U) != (uint32_t)0U) ||
\t\t(p_dev->data_read_size > (uint32_t)VL53L5CX_TEMPORARY_BUFFER_SIZE))
\t{
\t\treturn VL53L5CX_STATUS_ERROR;
\t}
\tstatus |= RdMulti(&(p_dev->platform), 0x0, p_dev->temp_buffer, p_dev->data_read_size);
\tif (status != VL53L5CX_STATUS_OK)
\t{
\t\treturn status;
\t}
\traw_streamcount = p_dev->temp_buffer[0];
\tSwapBuffer(p_dev->temp_buffer, (uint16_t)p_dev->data_read_size);

\t/* Pass 1: validate block alignment, bounds, core blocks, and exact 8B UI footer before mutating p_results */
\tfor (i = (uint32_t)16; (i + (uint32_t)4) <= (uint32_t)p_dev->data_read_size; i += (uint32_t)4)
\t{
\t\t(void)memcpy(&bh_val, &(p_dev->temp_buffer[i]), sizeof(bh_val));
\t\tbh_ptr = &bh_val;
\t\tif (bh_ptr->type == (uint32_t)0xf)
\t\t{
\t\t\tif ((bh_ptr->bytes == (uint32_t)0x0000000FU) && ((i + (uint32_t)8U) == (uint32_t)p_dev->data_read_size))
\t\t\t{
\t\t\t\tseen_mask |= (uint32_t)0x80000000U;
\t\t\t\tbreak;
\t\t\t}
\t\t\treturn VL53L5CX_STATUS_ERROR;
\t\t}
\t\tif ((bh_ptr->type > (uint32_t)0x1) && (bh_ptr->type < (uint32_t)0xd))
\t\t{
\t\t\tmsize = bh_ptr->type * bh_ptr->size;
\t\t}
\t\telse
\t\t{
\t\t\tmsize = bh_ptr->size;
\t\t}
\t\tif (((msize & (uint32_t)3U) != (uint32_t)0U) ||
\t\t\t(msize > ((uint32_t)p_dev->data_read_size - (uint32_t)8U)) ||
\t\t\t((i + (uint32_t)4U + msize) > ((uint32_t)p_dev->data_read_size - (uint32_t)8U)))
\t\t{
\t\t\treturn VL53L5CX_STATUS_ERROR;
\t\t}
\t\tswitch (bh_ptr->idx)
\t\t{
#ifndef VL53L5CX_DISABLE_AMBIENT_PER_SPAD
\t\tcase VL53L5CX_AMBIENT_RATE_IDX:
\t\t\tif ((msize == (uint32_t)0U) || (msize > sizeof(p_results->ambient_per_spad))) return VL53L5CX_STATUS_ERROR;
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_NB_SPADS_ENABLED
\t\tcase VL53L5CX_SPAD_COUNT_IDX:
\t\t\tif ((msize == (uint32_t)0U) || (msize > sizeof(p_results->nb_spads_enabled))) return VL53L5CX_STATUS_ERROR;
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_NB_TARGET_DETECTED
\t\tcase VL53L5CX_NB_TARGET_DETECTED_IDX:
\t\t\tif ((msize == (uint32_t)0U) || (msize > sizeof(p_results->nb_target_detected))) return VL53L5CX_STATUS_ERROR;
\t\t\tseen_mask |= (uint32_t)1U;
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_SIGNAL_PER_SPAD
\t\tcase VL53L5CX_SIGNAL_RATE_IDX:
\t\t\tif ((msize == (uint32_t)0U) || (msize > sizeof(p_results->signal_per_spad))) return VL53L5CX_STATUS_ERROR;
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_RANGE_SIGMA_MM
\t\tcase VL53L5CX_RANGE_SIGMA_MM_IDX:
\t\t\tif ((msize == (uint32_t)0U) || (msize > sizeof(p_results->range_sigma_mm))) return VL53L5CX_STATUS_ERROR;
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_DISTANCE_MM
\t\tcase VL53L5CX_DISTANCE_IDX:
\t\t\tif ((msize == (uint32_t)0U) || (msize > sizeof(p_results->distance_mm))) return VL53L5CX_STATUS_ERROR;
\t\t\tseen_mask |= (uint32_t)2U;
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_REFLECTANCE_PERCENT
\t\tcase VL53L5CX_REFLECTANCE_EST_PC_IDX:
\t\t\tif ((msize == (uint32_t)0U) || (msize > sizeof(p_results->reflectance))) return VL53L5CX_STATUS_ERROR;
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_TARGET_STATUS
\t\tcase VL53L5CX_TARGET_STATUS_IDX:
\t\t\tif ((msize == (uint32_t)0U) || (msize > sizeof(p_results->target_status))) return VL53L5CX_STATUS_ERROR;
\t\t\tseen_mask |= (uint32_t)4U;
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_MOTION_INDICATOR
\t\tcase VL53L5CX_MOTION_DETEC_IDX:
\t\t\tif ((msize == (uint32_t)0U) || (msize > sizeof(p_results->motion_indicator))) return VL53L5CX_STATUS_ERROR;
\t\t\tbreak;
#endif
\t\tdefault:
\t\t\tbreak;
\t\t}
\t\ti += msize;
\t}
\tif ((seen_mask & required_mask) != required_mask)
\t{
\t\treturn VL53L5CX_STATUS_ERROR;
\t}
\tp_dev->streamcount = raw_streamcount;

\t/* Pass 2: commit validated payload blocks into p_results prior to unit scaling */
\tfor (i = (uint32_t)16; (i + (uint32_t)4) <= (uint32_t)p_dev->data_read_size; i += (uint32_t)4)
\t{
\t\t(void)memcpy(&bh_val, &(p_dev->temp_buffer[i]), sizeof(bh_val));
\t\tbh_ptr = &bh_val;
\t\tif (bh_ptr->type == (uint32_t)0xf)
\t\t{
\t\t\tbreak;
\t\t}
\t\tif ((bh_ptr->type > (uint32_t)0x1) && (bh_ptr->type < (uint32_t)0xd))
\t\t{
\t\t\tmsize = bh_ptr->type * bh_ptr->size;
\t\t}
\t\telse
\t\t{
\t\t\tmsize = bh_ptr->size;
\t\t}

\t\tswitch (bh_ptr->idx)
\t\t{
#ifndef VL53L5CX_DISABLE_AMBIENT_PER_SPAD
\t\tcase VL53L5CX_AMBIENT_RATE_IDX:
\t\t\t(void)memcpy(p_results->ambient_per_spad, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_NB_SPADS_ENABLED
\t\tcase VL53L5CX_SPAD_COUNT_IDX:
\t\t\t(void)memcpy(p_results->nb_spads_enabled, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_NB_TARGET_DETECTED
\t\tcase VL53L5CX_NB_TARGET_DETECTED_IDX:
\t\t\t(void)memcpy(p_results->nb_target_detected, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_SIGNAL_PER_SPAD
\t\tcase VL53L5CX_SIGNAL_RATE_IDX:
\t\t\t(void)memcpy(p_results->signal_per_spad, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_RANGE_SIGMA_MM
\t\tcase VL53L5CX_RANGE_SIGMA_MM_IDX:
\t\t\t(void)memcpy(p_results->range_sigma_mm, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_DISTANCE_MM
\t\tcase VL53L5CX_DISTANCE_IDX:
\t\t\t(void)memcpy(p_results->distance_mm, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_REFLECTANCE_PERCENT
\t\tcase VL53L5CX_REFLECTANCE_EST_PC_IDX:
\t\t\t(void)memcpy(p_results->reflectance, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_TARGET_STATUS
\t\tcase VL53L5CX_TARGET_STATUS_IDX:
\t\t\t(void)memcpy(p_results->target_status, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_MOTION_INDICATOR
\t\tcase VL53L5CX_MOTION_DETEC_IDX:
\t\t\t(void)memcpy(&p_results->motion_indicator, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
\t\tdefault:
\t\t\tbreak;
\t\t}
\t\ti += msize;
\t}""",
                """\tuint32_t i, j, msize;
\tif ((p_dev->data_read_size == (uint32_t)0) || (p_dev->data_read_size > (uint32_t)VL53L5CX_TEMPORARY_BUFFER_SIZE))
\t{
\t\treturn VL53L5CX_STATUS_ERROR;
\t}
\tstatus |= RdMulti(&(p_dev->platform), 0x0, p_dev->temp_buffer, p_dev->data_read_size);
\tif (status != VL53L5CX_STATUS_OK)
\t{
\t\treturn status;
\t}
\tp_dev->streamcount = p_dev->temp_buffer[0];
\tSwapBuffer(p_dev->temp_buffer, (uint16_t)p_dev->data_read_size);

\t/* Start conversion at position 16 to avoid headers */
\tfor (i = (uint32_t)16; (i + (uint32_t)4) <= (uint32_t)p_dev->data_read_size; i += (uint32_t)4)
\t{
\t\tbh_ptr = (union Block_header *)&(p_dev->temp_buffer[i]);
\t\tif (bh_ptr->type == (uint32_t)0xf)
\t\t{
\t\t\tbreak;
\t\t}
\t\tif ((bh_ptr->type > (uint32_t)0x1) && (bh_ptr->type < (uint32_t)0xd))
\t\t{
\t\t\tmsize = bh_ptr->type * bh_ptr->size;
\t\t}
\t\telse
\t\t{
\t\t\tmsize = bh_ptr->size;
\t\t}
\t\tif ((i + (uint32_t)4 + msize) > (uint32_t)p_dev->data_read_size)
\t\t{
\t\t\tif ((i + (uint32_t)8) >= (uint32_t)p_dev->data_read_size)
\t\t\t{
\t\t\t\tbreak;
\t\t\t}
\t\t\treturn VL53L5CX_STATUS_ERROR;
\t\t}

\t\tswitch (bh_ptr->idx)
\t\t{
#ifndef VL53L5CX_DISABLE_AMBIENT_PER_SPAD
\t\tcase VL53L5CX_AMBIENT_RATE_IDX:
\t\t\tif (msize > sizeof(p_results->ambient_per_spad)) return VL53L5CX_STATUS_ERROR;
\t\t\t(void)memcpy(p_results->ambient_per_spad, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_NB_SPADS_ENABLED
\t\tcase VL53L5CX_SPAD_COUNT_IDX:
\t\t\tif (msize > sizeof(p_results->nb_spads_enabled)) return VL53L5CX_STATUS_ERROR;
\t\t\t(void)memcpy(p_results->nb_spads_enabled, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_NB_TARGET_DETECTED
\t\tcase VL53L5CX_NB_TARGET_DETECTED_IDX:
\t\t\tif (msize > sizeof(p_results->nb_target_detected)) return VL53L5CX_STATUS_ERROR;
\t\t\t(void)memcpy(p_results->nb_target_detected, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_SIGNAL_PER_SPAD
\t\tcase VL53L5CX_SIGNAL_RATE_IDX:
\t\t\tif (msize > sizeof(p_results->signal_per_spad)) return VL53L5CX_STATUS_ERROR;
\t\t\t(void)memcpy(p_results->signal_per_spad, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_RANGE_SIGMA_MM
\t\tcase VL53L5CX_RANGE_SIGMA_MM_IDX:
\t\t\tif (msize > sizeof(p_results->range_sigma_mm)) return VL53L5CX_STATUS_ERROR;
\t\t\t(void)memcpy(p_results->range_sigma_mm, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_DISTANCE_MM
\t\tcase VL53L5CX_DISTANCE_IDX:
\t\t\tif (msize > sizeof(p_results->distance_mm)) return VL53L5CX_STATUS_ERROR;
\t\t\t(void)memcpy(p_results->distance_mm, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_REFLECTANCE_PERCENT
\t\tcase VL53L5CX_REFLECTANCE_EST_PC_IDX:
\t\t\tif (msize > sizeof(p_results->reflectance)) return VL53L5CX_STATUS_ERROR;
\t\t\t(void)memcpy(p_results->reflectance, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_TARGET_STATUS
\t\tcase VL53L5CX_TARGET_STATUS_IDX:
\t\t\tif (msize > sizeof(p_results->target_status)) return VL53L5CX_STATUS_ERROR;
\t\t\t(void)memcpy(p_results->target_status, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_MOTION_INDICATOR
\t\tcase VL53L5CX_MOTION_DETEC_IDX:
\t\t\tif (msize > sizeof(p_results->motion_indicator)) return VL53L5CX_STATUS_ERROR;
\t\t\t(void)memcpy(&p_results->motion_indicator, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
\t\tdefault:
\t\t\tbreak;
\t\t}
\t\ti += msize;
\t}""",
                """\tuint32_t i, j, msize;
\tif ((p_dev->data_read_size == (uint32_t)0) || (p_dev->data_read_size > (uint32_t)VL53L5CX_TEMPORARY_BUFFER_SIZE))
\t{
\t\treturn VL53L5CX_STATUS_ERROR;
\t}
\tstatus |= RdMulti(&(p_dev->platform), 0x0, p_dev->temp_buffer, p_dev->data_read_size);
\tif (status != VL53L5CX_STATUS_OK)
\t{
\t\treturn status;
\t}
\tp_dev->streamcount = p_dev->temp_buffer[0];
\tSwapBuffer(p_dev->temp_buffer, (uint16_t)p_dev->data_read_size);

\t/* Start conversion at position 16 to avoid headers */
\tfor (i = (uint32_t)16; (i + (uint32_t)4) <= (uint32_t)p_dev->data_read_size; i += (uint32_t)4)
\t{
\t\tbh_ptr = (union Block_header *)&(p_dev->temp_buffer[i]);
\t\tif ((bh_ptr->type > (uint32_t)0x1) && (bh_ptr->type < (uint32_t)0xd))
\t\t{
\t\t\tmsize = bh_ptr->type * bh_ptr->size;
\t\t}
\t\telse
\t\t{
\t\t\tmsize = bh_ptr->size;
\t\t}
\t\tif ((i + (uint32_t)4 + msize) > (uint32_t)p_dev->data_read_size)
\t\t{
\t\t\treturn VL53L5CX_STATUS_ERROR;
\t\t}

\t\tswitch (bh_ptr->idx)
\t\t{
#ifndef VL53L5CX_DISABLE_AMBIENT_PER_SPAD
\t\tcase VL53L5CX_AMBIENT_RATE_IDX:
\t\t\tif (msize > sizeof(p_results->ambient_per_spad)) return VL53L5CX_STATUS_ERROR;
\t\t\t(void)memcpy(p_results->ambient_per_spad, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_NB_SPADS_ENABLED
\t\tcase VL53L5CX_SPAD_COUNT_IDX:
\t\t\tif (msize > sizeof(p_results->nb_spads_enabled)) return VL53L5CX_STATUS_ERROR;
\t\t\t(void)memcpy(p_results->nb_spads_enabled, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_NB_TARGET_DETECTED
\t\tcase VL53L5CX_NB_TARGET_DETECTED_IDX:
\t\t\tif (msize > sizeof(p_results->nb_target_detected)) return VL53L5CX_STATUS_ERROR;
\t\t\t(void)memcpy(p_results->nb_target_detected, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_SIGNAL_PER_SPAD
\t\tcase VL53L5CX_SIGNAL_RATE_IDX:
\t\t\tif (msize > sizeof(p_results->signal_per_spad)) return VL53L5CX_STATUS_ERROR;
\t\t\t(void)memcpy(p_results->signal_per_spad, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_RANGE_SIGMA_MM
\t\tcase VL53L5CX_RANGE_SIGMA_MM_IDX:
\t\t\tif (msize > sizeof(p_results->range_sigma_mm)) return VL53L5CX_STATUS_ERROR;
\t\t\t(void)memcpy(p_results->range_sigma_mm, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_DISTANCE_MM
\t\tcase VL53L5CX_DISTANCE_IDX:
\t\t\tif (msize > sizeof(p_results->distance_mm)) return VL53L5CX_STATUS_ERROR;
\t\t\t(void)memcpy(p_results->distance_mm, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_REFLECTANCE_PERCENT
\t\tcase VL53L5CX_REFLECTANCE_EST_PC_IDX:
\t\t\tif (msize > sizeof(p_results->reflectance)) return VL53L5CX_STATUS_ERROR;
\t\t\t(void)memcpy(p_results->reflectance, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_TARGET_STATUS
\t\tcase VL53L5CX_TARGET_STATUS_IDX:
\t\t\tif (msize > sizeof(p_results->target_status)) return VL53L5CX_STATUS_ERROR;
\t\t\t(void)memcpy(p_results->target_status, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
#ifndef VL53L5CX_DISABLE_MOTION_INDICATOR
\t\tcase VL53L5CX_MOTION_DETEC_IDX:
\t\t\tif (msize > sizeof(p_results->motion_indicator)) return VL53L5CX_STATUS_ERROR;
\t\t\t(void)memcpy(&p_results->motion_indicator, &(p_dev->temp_buffer[i + (uint32_t)4]), msize);
\t\t\tbreak;
#endif
\t\tdefault:
\t\t\tbreak;
\t\t}
\t\ti += msize;
\t}""",
            ),
        ],
    ),
    (
        "SparkFun_VL53L5CX_IO.cpp",
        [
            (
                "write_multiple_bytes_block_write",
                """        // TODO write a subsection of the buffer rather than byte wise
        for (uint16_t x = 0; x < len; x++)
            _i2cPort->write(buffer[startSpot + x]); // Write a portion of the payload to the bus""",
                "        _i2cPort->write(&buffer[startSpot], (size_t)len);",
            ),
            (
                "read_multiple_bytes_error_code",
                """        _i2cPort->requestFrom((uint8_t)_address, (uint8_t)bytesToRead);
        if (_i2cPort->available())
        {
            for (uint16_t x = 0; x < bytesToRead; x++)
                buffer[offset + x] = _i2cPort->read();
        }
        else
            return (false); // Sensor did not respond""",
                """        const uint8_t got = _i2cPort->requestFrom((uint8_t)_address, (uint8_t)bytesToRead);
        if (got == bytesToRead && _i2cPort->available() >= bytesToRead)
        {
            for (uint16_t x = 0; x < bytesToRead; x++)
                buffer[offset + x] = _i2cPort->read();
        }
        else
            return (255); // Non-zero VL53L5CX_STATUS_ERROR on short/missing I2C read""",
            ),
            (
                "read_multiple_bytes_per_chunk_reg_addr",
                """    // Write address to read from
    _i2cPort->beginTransmission(_address);
    _i2cPort->write(highByte(registerAddress));
    _i2cPort->write(lowByte(registerAddress));
    i2cError = _i2cPort->endTransmission(false); // Do not release bus
    if (i2cError != 0)
        return (i2cError);

    // Read bytes up to max transaction size
    uint16_t bytesToReadRemaining = bufferSize;
    uint16_t offset = 0;
    while (bytesToReadRemaining > 0)
    {
        // Limit to 32 bytes or whatever the buffer limit is for given platform
        uint16_t bytesToRead = bytesToReadRemaining;
        if (bytesToRead > wireMaxPacketSize)
            bytesToRead = wireMaxPacketSize;

        const uint8_t got = _i2cPort->requestFrom((uint8_t)_address, (uint8_t)bytesToRead);""",
                """    // Read bytes up to max transaction size, sending 16-bit sub-address per chunk
    uint16_t bytesToReadRemaining = bufferSize;
    uint16_t offset = 0;
    while (bytesToReadRemaining > 0)
    {
        uint16_t bytesToRead = bytesToReadRemaining;
        if (bytesToRead > wireMaxPacketSize)
            bytesToRead = wireMaxPacketSize;

        const uint16_t curReg = static_cast<uint16_t>(registerAddress + offset);
        _i2cPort->beginTransmission(_address);
        _i2cPort->write(highByte(curReg));
        _i2cPort->write(lowByte(curReg));
        i2cError = _i2cPort->endTransmission(false);
        if (i2cError != 0)
            return (i2cError);

        const uint8_t got = _i2cPort->requestFrom((uint8_t)_address, (uint8_t)bytesToRead);""",
            ),
        ],
    ),
    (
        "SparkFun_VL53L5CX_Library.cpp",
        [
            (
                "device_and_revision_id_check",
                "    if ((revisionId != REVISION_ID) && (deviceId != DEVICE_ID))",
                "    if ((revisionId != REVISION_ID) || (deviceId != DEVICE_ID))",
            ),
        ],
    ),
    (
        "SparkFun_VL53L5CX_Library_Constants.h",
        [
            (
                "i2c_buffer_size_128",
                "const uint8_t I2C_BUFFER_SIZE = 32;",
                "const uint8_t I2C_BUFFER_SIZE = 128;",
            ),
        ],
    ),
    (
        "platform.h",
        [
            (
                "disable_unused_vl53l5cx_outputs_124b_frame",
                """// #define VL53L5CX_DISABLE_AMBIENT_PER_SPAD
// #define VL53L5CX_DISABLE_NB_SPADS_ENABLED
// #define VL53L5CX_DISABLE_NB_TARGET_DETECTED
// #define VL53L5CX_DISABLE_SIGNAL_PER_SPAD
// #define VL53L5CX_DISABLE_RANGE_SIGMA_MM
// #define VL53L5CX_DISABLE_DISTANCE_MM
// #define VL53L5CX_DISABLE_REFLECTANCE_PERCENT
// #define VL53L5CX_DISABLE_TARGET_STATUS
// #define VL53L5CX_DISABLE_MOTION_INDICATOR""",
                """#define VL53L5CX_DISABLE_AMBIENT_PER_SPAD
#define VL53L5CX_DISABLE_NB_SPADS_ENABLED
// #define VL53L5CX_DISABLE_NB_TARGET_DETECTED
#define VL53L5CX_DISABLE_SIGNAL_PER_SPAD
#define VL53L5CX_DISABLE_RANGE_SIGMA_MM
// #define VL53L5CX_DISABLE_DISTANCE_MM
#define VL53L5CX_DISABLE_REFLECTANCE_PERCENT
// #define VL53L5CX_DISABLE_TARGET_STATUS
#define VL53L5CX_DISABLE_MOTION_INDICATOR""",
            ),
        ],
    ),
    (
        "platform.cpp",
        [
            (
                "waitms_wdt_include",
                '#include "platform.h"',
                '#include "platform.h"\n#ifdef ESP32\n#include <esp_task_wdt.h>\n#endif',
            ),
            (
                "rdbyte_propagate_i2c_error",
                """uint8_t RdByte(VL53L5CX_Platform *p_platform, uint16_t RegisterAdress, uint8_t *p_value)
{
\t*p_value = p_platform->VL53L5CX_i2c->readSingleByte(RegisterAdress);
\treturn 0;
}""",
                """uint8_t RdByte(VL53L5CX_Platform *p_platform, uint16_t RegisterAdress, uint8_t *p_value)
{
\treturn p_platform->VL53L5CX_i2c->readMultipleBytes(RegisterAdress, p_value, 1);
}""",
            ),
            (
                "waitms_wdt_reset",
                """uint8_t WaitMs(VL53L5CX_Platform *p_platform, uint32_t TimeMs)
{
\tdelay(TimeMs);
\treturn 0;
}""",
                """uint8_t WaitMs(VL53L5CX_Platform *p_platform, uint32_t TimeMs)
{
\t(void)p_platform;
#ifdef ESP32
\tif (esp_task_wdt_status(nullptr) == ESP_OK)
\t{
\t\tesp_task_wdt_reset();
\t}
#endif
\tdelay(TimeMs);
\treturn 0;
}""",
            ),
        ],
    ),
]


def apply_patches(lib_src_dir: Path) -> None:
    if not lib_src_dir.is_dir():
        raise RuntimeError(f"[patch_vl53l5cx] Library src dir missing: {lib_src_dir}")
    for filename, replacements in PATCH_SPECS:
        _patch_file(lib_src_dir / filename, replacements)


if env is not None:
    libdeps_dir = Path(env.subst("$PROJECT_LIBDEPS_DIR")) / env.subst("$PIOENV")
    apply_patches(libdeps_dir / "SparkFun VL53L5CX Arduino Library" / "src")
