const CM = "My OPSWAT Central Management";
const DRIVE = "MetaDefender Drive";

export const REPORT_SYNC_REASON_MESSAGES = {
  not_connected: [
    "REPORT_SYNC_REASON_NOT_CONNECTED",
    `${DRIVE} is not connected to ${CM}. Please try again.`,
  ],
  no_network: [
    "REPORT_SYNC_REASON_NO_NETWORK",
    `${DRIVE} has no network connection. Please check the network connection and try again.`,
  ],
  not_supported: [
    "REPORT_SYNC_REASON_NOT_SUPPORTED",
    `The current version of ${CM} does not support report synchronization. Please try again.`,
  ],
  invalid_report_id: [
    "REPORT_SYNC_REASON_INVALID_REPORT_ID",
    "The report name is not valid. Please try again.",
  ],
  report_file_missing: [
    "REPORT_SYNC_REASON_REPORT_FILE_MISSING",
    `The report file is missing or corrupted on ${DRIVE}. Please try again.`,
  ],
  pdf_report_missing: [
    "REPORT_SYNC_REASON_PDF_REPORT_MISSING",
    `The report data was synced but the PDF report is missing on ${DRIVE}. Please try again.`,
  ],
  text_report_missing: [
    "REPORT_SYNC_REASON_TEXT_REPORT_MISSING",
    `The report data was synced but the text report is missing on ${DRIVE}. Please try again.`,
  ],
  pdf_and_text_reports_missing: [
    "REPORT_SYNC_REASON_PDF_AND_TEXT_REPORTS_MISSING",
    `The report data was synced but the PDF and text reports are missing on ${DRIVE}. Please try again.`,
  ],
  rejected: [
    "REPORT_SYNC_REASON_REJECTED",
    `${CM} rejected the report. Please try again.`,
  ],
  unexpected_response: [
    "REPORT_SYNC_REASON_UNEXPECTED_RESPONSE",
    `${CM} returned an unexpected response. Please try again later.`,
  ],
  cancelled: [
    "REPORT_SYNC_REASON_CANCELLED",
    "The report synchronization was cancelled. Please try again.",
  ],
  dns_failure: [
    "REPORT_SYNC_REASON_DNS_FAILURE",
    `Could not find the ${CM} server. Please check the DNS settings of the network.`,
  ],
  connection_refused: [
    "REPORT_SYNC_REASON_CONNECTION_REFUSED",
    `The connection to ${CM} was refused. A firewall may be blocking it.`,
  ],
  host_unreachable: [
    "REPORT_SYNC_REASON_HOST_UNREACHABLE",
    `${CM} is unreachable from the current network. Please check the network gateway or routing.`,
  ],
  connection_failed: [
    "REPORT_SYNC_REASON_CONNECTION_FAILED",
    `Could not connect to ${CM}. A firewall may be blocking the connection.`,
  ],
  connect_timeout: [
    "REPORT_SYNC_REASON_CONNECT_TIMEOUT",
    `Could not connect to ${CM} in time. The network may be blocking the connection.`,
  ],
  upload_timeout: [
    "REPORT_SYNC_REASON_UPLOAD_TIMEOUT",
    `The upload to ${CM} took too long. The network may be slow.`,
  ],
  timeout: [
    "REPORT_SYNC_REASON_TIMEOUT",
    `The connection to ${CM} timed out. The network may be slow or blocked.`,
  ],
  connection_interrupted: [
    "REPORT_SYNC_REASON_CONNECTION_INTERRUPTED",
    `The connection to ${CM} was interrupted during the upload. Please try again.`,
  ],
  proxy_failure: [
    "REPORT_SYNC_REASON_PROXY_FAILURE",
    "Could not connect through the proxy server. Please check the proxy settings.",
  ],
  redirected: [
    "REPORT_SYNC_REASON_REDIRECTED",
    "The network redirected the connection. A Wi-Fi sign-in page or proxy may require login.",
  ],
  certificate_date_invalid: [
    "REPORT_SYNC_REASON_CERTIFICATE_DATE_INVALID",
    `The secure connection failed because a certificate is expired or not yet valid. Please check the date and time on ${DRIVE}.`,
  ],
  certificate_untrusted: [
    "REPORT_SYNC_REASON_CERTIFICATE_UNTRUSTED",
    "The secure connection failed because the certificate is not trusted. A proxy or firewall may be inspecting HTTPS traffic.",
  ],
  certificate_name_mismatch: [
    "REPORT_SYNC_REASON_CERTIFICATE_NAME_MISMATCH",
    `The secure connection failed because the server certificate does not match ${CM}. Please try again.`,
  ],
  secure_connection_failed: [
    "REPORT_SYNC_REASON_SECURE_CONNECTION_FAILED",
    `Could not establish a secure connection to ${CM}. Please try again.`,
  ],
  network_error: [
    "REPORT_SYNC_REASON_NETWORK_ERROR",
    `A network error occurred while contacting ${CM}. Please try again.`,
  ],
};

const UNKNOWN_REASON = [
  "REPORT_SYNC_REASON_UNKNOWN",
  `The report could not be synced to ${CM}. Please try again.`,
];

export function reportSyncReasonMessage(t, reason) {
  const known = Object.prototype.hasOwnProperty.call(
    REPORT_SYNC_REASON_MESSAGES,
    reason,
  );
  const [key, fallback] = known
    ? REPORT_SYNC_REASON_MESSAGES[reason]
    : UNKNOWN_REASON;
  if (typeof t !== "function") {
    return fallback;
  }
  return t(key, fallback);
}
